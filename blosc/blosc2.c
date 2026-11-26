/*********************************************************************
  Blosc - Blocked Shuffling and Compression Library

  Copyright (c) 2021  Blosc Development Team <blosc@blosc.org>
  https://blosc.org
  License: BSD 3-Clause (see LICENSE.txt)

  See LICENSE.txt for details about copyright and rights to use.
**********************************************************************/


#include "blosc2.h"
#include "blosc-private.h"
#include "../plugins/codecs/zfp/blosc2-zfp.h"
#include "frame.h"
#include "sframe.h"
#include "b2nd-private.h"
#include "schunk-private.h"

#if defined(USING_CMAKE)
  #include "config.h"
#endif /*  USING_CMAKE */
#include "context.h"

#include "shuffle.h"
#include "delta.h"
#include "trunc-prec.h"
#include "blosclz.h"
#include "stune.h"
#include "blosc2/codecs-registry.h"
#include "blosc2/filters-registry.h"
#include "blosc2/tuners-registry.h"

#include "lz4.h"
#define LZ4_HC_STATIC_LINKING_ONLY
#include "lz4hc.h"
#if defined(HAVE_ZLIB_NG)
#ifdef ZLIB_COMPAT
  #include "zlib.h"
#else
  #include "zlib-ng.h"
#endif
#elif defined(HAVE_ZLIB)
  #include "zlib.h"
#endif /*  HAVE_MINIZ */
#if defined(HAVE_ZSTD)
  #include "zstd.h"
  #include "zstd_errors.h"
  // #include "cover.h"  // for experimenting with fast cover training for building dicts
  #include "zdict.h"
#endif /*  HAVE_ZSTD */

#if defined(_WIN32) && !defined(__MINGW32__)
  #include <windows.h>
  #include <malloc.h>
  #include <process.h>
  #define getpid _getpid
#endif  /* _WIN32 */

#include "threading.h"

#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <string.h>
#include <sys/types.h>
#include <assert.h>
#include <math.h>
#include <stdint.h>


/* Synchronization variables */

/* Global context for non-contextual API */
static blosc2_context* g_global_context;
static blosc2_pthread_mutex_t global_comp_mutex;
static int g_compressor = BLOSC_BLOSCLZ;
static int g_delta = 0;
/* The default splitmode */
static int32_t g_splitmode = BLOSC_FORWARD_COMPAT_SPLIT;
/* the compressor to use by default */
static int16_t g_nthreads = 1;
static int32_t g_force_blocksize = 0;
static int g_initlib = 0;
static blosc2_schunk* g_schunk = NULL;   /* the pointer to super-chunk */

blosc2_codec g_codecs[256] = {0};
uint8_t g_ncodecs = 0;

static blosc2_filter g_filters[256] = {0};
static uint64_t g_nfilters = 0;

static blosc2_io_cb g_ios[256] = {0};
static uint64_t g_nio = 0;

blosc2_tuner g_tuners[256] = {0};
int g_ntuners = 0;

static int g_tuner = BLOSC_STUNE;

struct blosc_job_group {
  blosc2_context *context;
  int32_t next_block;
  int32_t next_output_block;
  int32_t blocks_completed;
  int32_t active_workers;
  int32_t pending_workers;
  int32_t output_bytes;
  int giveup_code;
  int dref_not_init;
  bool static_schedule;
  bool completed;
  blosc2_pthread_mutex_t mutex;
  blosc2_pthread_mutex_t delta_mutex;
  blosc2_pthread_cond_t delta_cv;
  blosc2_pthread_cond_t completion_cv;
};

struct blosc_job_queue_entry {
  struct blosc_job_group *job;
  int32_t logical_tid;
  struct blosc_job_queue_entry *next;
};

struct blosc_shared_pool {
  int16_t nthreads;
  int16_t shutdown;
  int32_t context_refs;
  int32_t active_jobs;
  blosc2_pthread_t *threads;
  struct thread_context *thread_contexts;
  blosc2_pthread_mutex_t mutex;
  blosc2_pthread_cond_t work_cv;
  blosc2_pthread_cond_t idle_cv;
  struct blosc_job_queue_entry *job_queue_head;
  struct blosc_job_queue_entry *job_queue_tail;
  struct blosc_shared_pool *next;
#if !defined(_WIN32)
  pthread_attr_t ct_attr;
#endif
};

// Forward declarations
static int init_callback_threads(blosc2_context *context);
static int release_thread_backend(blosc2_context *context);
static int attach_shared_pool(blosc2_context *context);
#if defined(_WIN32)
static int init_threadpool(blosc2_context *context);
#endif
static int parallel_blosc(blosc2_context* context);

static inline bool checked_mul_size(size_t a, size_t b, size_t* out) {
  if (a != 0 && b > SIZE_MAX / a) {
    return false;
  }
  *out = a * b;
  return true;
}

static inline bool checked_add_size(size_t a, size_t b, size_t* out) {
  if (a > SIZE_MAX - b) {
    return false;
  }
  *out = a + b;
  return true;
}

/* global variable to change threading backend from Blosc-managed to caller-managed */
static blosc_threads_callback threads_callback = 0;
static void *threads_callback_data = 0;
static blosc2_pthread_mutex_t pool_registry_mutex;
static struct blosc_shared_pool *shared_pools = NULL;
/* Incremented each time blosc2_destroy() tears down the pool registry.
 * Contexts store the epoch at attach time; a mismatch means the pool they
 * hold a pointer to has already been freed. */
static volatile int32_t g_destroy_count = 0;


/* non-threadsafe function should be called before any other Blosc function in
   order to change how threads are managed */
void blosc2_set_threads_callback(blosc_threads_callback callback, void *callback_data)
{
  threads_callback = callback;
  threads_callback_data = callback_data;
}

typedef struct {
  void (*dojob)(void *);
  void *jobdata;
} blosc2_parallel_job_data;

static void *blosc2_parallel_pthread_entry(void *arg) {
  blosc2_parallel_job_data *job = (blosc2_parallel_job_data *)arg;
  job->dojob(job->jobdata);
  return NULL;
}

int blosc2_run_parallel(int16_t nthreads, void (*dojob)(void *),
                        size_t jobdata_elsize, void *jobdata) {
  if (nthreads <= 0 || dojob == NULL || jobdata == NULL || jobdata_elsize == 0) {
    return BLOSC2_ERROR_INVALID_PARAM;
  }

  if (nthreads == 1) {
    dojob(jobdata);
    return BLOSC2_ERROR_SUCCESS;
  }

  if (threads_callback != NULL) {
    threads_callback(threads_callback_data, dojob, nthreads, jobdata_elsize, jobdata);
    return BLOSC2_ERROR_SUCCESS;
  }

  blosc2_pthread_t *threads = malloc((size_t)nthreads * sizeof(blosc2_pthread_t));
  blosc2_parallel_job_data *jobs = malloc((size_t)nthreads * sizeof(blosc2_parallel_job_data));
  if (threads == NULL || jobs == NULL) {
    free(threads);
    free(jobs);
    return BLOSC2_ERROR_MEMORY_ALLOC;
  }

  int16_t started = 0;
  for (int16_t i = 0; i < nthreads; ++i) {
    jobs[i].dojob = dojob;
    jobs[i].jobdata = (uint8_t *)jobdata + (size_t)i * jobdata_elsize;
    int err = blosc2_pthread_create(&threads[i], NULL, blosc2_parallel_pthread_entry, &jobs[i]);
    if (err != 0) {
      break;
    }
    ++started;
  }
  for (int16_t i = 0; i < started; ++i) {
    blosc2_pthread_join(threads[i], NULL);
  }
  free(threads);
  free(jobs);

  return started == nthreads ? BLOSC2_ERROR_SUCCESS : BLOSC2_ERROR_THREAD_CREATE;
}


/* A function for aligned malloc that is portable */
static uint8_t* my_malloc(size_t size) {
  void* block = NULL;
  int res = 0;
  /* Keep aligned allocations valid under Valgrind and POSIX wrappers. */
  if (size == 0) {
    size = 1;
  }

/* Do an alignment to 32 bytes because AVX2 is supported */
#if defined(_WIN32)
  /* A (void *) cast needed for avoiding a warning with MINGW :-/ */
  block = (void *)_aligned_malloc(size, 32);
#elif _POSIX_C_SOURCE >= 200112L || _XOPEN_SOURCE >= 600
  /* Platform does have an implementation of posix_memalign */
  res = posix_memalign(&block, 32, size);
#else
  block = malloc(size);
#endif  /* _WIN32 */

  if (block == NULL || res != 0) {
    BLOSC_TRACE_ERROR("Error allocating memory!");
    return NULL;
  }

  return (uint8_t*)block;
}


/* Release memory booked by my_malloc */
static void my_free(void* block) {
#if defined(_WIN32)
  _aligned_free(block);
#else
  free(block);
#endif  /* _WIN32 */
}


/*
 * Conversion routines between compressor and compression libraries
 */

/* Return the library code associated with the compressor name */
static int compname_to_clibcode(const char* compname) {
  if (strcmp(compname, BLOSC_BLOSCLZ_COMPNAME) == 0)
    return BLOSC_BLOSCLZ_LIB;
  if (strcmp(compname, BLOSC_LZ4_COMPNAME) == 0)
    return BLOSC_LZ4_LIB;
  if (strcmp(compname, BLOSC_LZ4HC_COMPNAME) == 0)
    return BLOSC_LZ4_LIB;
  if (strcmp(compname, BLOSC_ZLIB_COMPNAME) == 0)
    return BLOSC_ZLIB_LIB;
  if (strcmp(compname, BLOSC_ZSTD_COMPNAME) == 0)
    return BLOSC_ZSTD_LIB;
  for (int i = 0; i < g_ncodecs; ++i) {
    if (strcmp(compname, g_codecs[i].compname) == 0)
      return g_codecs[i].complib;
  }
  return BLOSC2_ERROR_NOT_FOUND;
}

/* Return the library name associated with the compressor code */
static const char* clibcode_to_clibname(int clibcode) {
  if (clibcode == BLOSC_BLOSCLZ_LIB) return BLOSC_BLOSCLZ_LIBNAME;
  if (clibcode == BLOSC_LZ4_LIB) return BLOSC_LZ4_LIBNAME;
  if (clibcode == BLOSC_ZLIB_LIB) return BLOSC_ZLIB_LIBNAME;
  if (clibcode == BLOSC_ZSTD_LIB) return BLOSC_ZSTD_LIBNAME;
  for (int i = 0; i < g_ncodecs; ++i) {
    if (clibcode == g_codecs[i].complib)
      return g_codecs[i].compname;
  }
  return NULL;                  /* should never happen */
}


/*
 * Conversion routines between compressor names and compressor codes
 */

/* Get the compressor name associated with the compressor code */
int blosc2_compcode_to_compname(int compcode, const char** compname) {
  int code = -1;    /* -1 means non-existent compressor code */
  const char* name = NULL;

  if (compcode == BLOSC_BLOSCLZ) {
    code = BLOSC_BLOSCLZ;
    name = BLOSC_BLOSCLZ_COMPNAME;
  } else if (compcode == BLOSC_LZ4) {
    code = BLOSC_LZ4;
    name = BLOSC_LZ4_COMPNAME;
  } else if (compcode == BLOSC_LZ4HC) {
    code = BLOSC_LZ4HC;
    name = BLOSC_LZ4HC_COMPNAME;
  } else if (compcode == BLOSC_ZLIB) {
#if defined(HAVE_ZLIB)
    code = BLOSC_ZLIB;
#endif /* HAVE_ZLIB */
    name = BLOSC_ZLIB_COMPNAME;
  } else if (compcode == BLOSC_ZSTD) {
#if defined(HAVE_ZSTD)
    code = BLOSC_ZSTD;
#endif /* HAVE_ZSTD */
    name = BLOSC_ZSTD_COMPNAME;
  } else {
    for (int i = 0; i < g_ncodecs; ++i) {
      if (compcode == g_codecs[i].compcode) {
        code = compcode;
        name = g_codecs[i].compname;
        break;
      }
    }
  }

  *compname = name;
  return code;
}

/* Get the compressor code for the compressor name. -1 if it is not available */
int blosc2_compname_to_compcode(const char* compname) {
  int code = -1;  /* -1 means non-existent compressor code */

  if (strcmp(compname, BLOSC_BLOSCLZ_COMPNAME) == 0) {
    code = BLOSC_BLOSCLZ;
  }
  else if (strcmp(compname, BLOSC_LZ4_COMPNAME) == 0) {
    code = BLOSC_LZ4;
  }
  else if (strcmp(compname, BLOSC_LZ4HC_COMPNAME) == 0) {
    code = BLOSC_LZ4HC;
  }
#if defined(HAVE_ZLIB)
  else if (strcmp(compname, BLOSC_ZLIB_COMPNAME) == 0) {
    code = BLOSC_ZLIB;
  }
#endif /*  HAVE_ZLIB */
#if defined(HAVE_ZSTD)
  else if (strcmp(compname, BLOSC_ZSTD_COMPNAME) == 0) {
    code = BLOSC_ZSTD;
  }
#endif /*  HAVE_ZSTD */
  else{
    for (int i = 0; i < g_ncodecs; ++i) {
      if (strcmp(compname, g_codecs[i].compname) == 0) {
        code = g_codecs[i].compcode;
        break;
      }
    }
  }
  return code;
}


/* Maximum expansion (in bytes) declared by the codec registered for a compcode (0 if unregistered or undeclared). */
static int32_t find_codec_max_expansion(int compcode) {
  for (int i = 0; i < g_ncodecs; ++i) {
    if (g_codecs[i].compcode == compcode) {
      return g_codecs[i].max_expansion;
    }
  }
  return 0;
}


/* Convert compressor code to blosc compressor format code */
static int compcode_to_compformat(int compcode) {
  switch (compcode) {
    case BLOSC_BLOSCLZ: return BLOSC_BLOSCLZ_FORMAT;
    case BLOSC_LZ4:     return BLOSC_LZ4_FORMAT;
    case BLOSC_LZ4HC:   return BLOSC_LZ4HC_FORMAT;

#if defined(HAVE_ZLIB)
    case BLOSC_ZLIB:    return BLOSC_ZLIB_FORMAT;
#endif /*  HAVE_ZLIB */

#if defined(HAVE_ZSTD)
    case BLOSC_ZSTD:    return BLOSC_ZSTD_FORMAT;
      break;
#endif /*  HAVE_ZSTD */
    default:
      return BLOSC_UDCODEC_FORMAT;
  }
  BLOSC_ERROR(BLOSC2_ERROR_FAILURE);
}


/* Convert compressor code to blosc compressor format version */
static int compcode_to_compversion(int compcode) {
  /* Write compressor format */
  switch (compcode) {
    case BLOSC_BLOSCLZ:
      return BLOSC_BLOSCLZ_VERSION_FORMAT;
    case BLOSC_LZ4:
      return BLOSC_LZ4_VERSION_FORMAT;
    case BLOSC_LZ4HC:
      return BLOSC_LZ4HC_VERSION_FORMAT;

#if defined(HAVE_ZLIB)
    case BLOSC_ZLIB:
      return BLOSC_ZLIB_VERSION_FORMAT;
      break;
#endif /*  HAVE_ZLIB */

#if defined(HAVE_ZSTD)
    case BLOSC_ZSTD:
      return BLOSC_ZSTD_VERSION_FORMAT;
      break;
#endif /*  HAVE_ZSTD */
    default:
      for (int i = 0; i < g_ncodecs; ++i) {
        if (compcode == g_codecs[i].compcode) {
          return g_codecs[i].version;
        }
      }
  }
  return BLOSC2_ERROR_FAILURE;
}


static int lz4_wrap_compress(const char* input, size_t input_length,
                             char* output, size_t maxout, int accel,
                             struct thread_context* thread_context) {
  int cbytes;
  blosc2_context* context = thread_context->parent_context;
  if (context->use_dict && context->dict_cdict != NULL) {
    if (thread_context->lz4_cstream == NULL) {
      thread_context->lz4_cstream = LZ4_createStream();
    }
    // Reset the thread stream to dict-only context before each block so that
    // each compressed block references only the dictionary (not prior blocks).
    // This ensures independent decompressibility with LZ4_decompress_safe_usingDict.
    LZ4_loadDict((LZ4_stream_t*)thread_context->lz4_cstream,
                 (const char*)context->dict_buffer, (int)context->dict_size);
    cbytes = LZ4_compress_fast_continue((LZ4_stream_t*)thread_context->lz4_cstream,
                                        input, output, (int)input_length, (int)maxout, accel);
  } else {
    cbytes = LZ4_compress_fast(input, output, (int)input_length, (int)maxout, accel);
  }
  return cbytes;
}


static int lz4hc_wrap_compress(const char* input, size_t input_length,
                               char* output, size_t maxout, int clevel,
                               struct thread_context* thread_context) {
  int cbytes;
  if (input_length > (size_t)(UINT32_C(2) << 30))
    return BLOSC2_ERROR_2GB_LIMIT;
  blosc2_context* context = thread_context->parent_context;
  /* clevel for lz4hc goes up to 12, at least in LZ4 1.7.5
   * but levels larger than 9 do not buy much compression. */
  if (context->use_dict && context->dict_cdict != NULL) {
    if (thread_context->lz4hc_cstream == NULL) {
      thread_context->lz4hc_cstream = LZ4_createStreamHC();
    }
    // Reset to dict-only context (with correct clevel) before each block.
    LZ4_resetStreamHC_fast((LZ4_streamHC_t*)thread_context->lz4hc_cstream, clevel);
    LZ4_loadDictHC((LZ4_streamHC_t*)thread_context->lz4hc_cstream,
                   (const char*)context->dict_buffer, (int)context->dict_size);
    cbytes = LZ4_compress_HC_continue((LZ4_streamHC_t*)thread_context->lz4hc_cstream,
                                      input, output, (int)input_length, (int)maxout);
  } else {
    cbytes = LZ4_compress_HC(input, output, (int)input_length, (int)maxout, clevel);
  }
  return cbytes;
}


static int lz4_wrap_decompress(const char* input, size_t compressed_length,
                               char* output, size_t maxout,
                               struct thread_context* thread_context) {
  int nbytes;
  blosc2_context* context = thread_context->parent_context;
  if (context->use_dict && context->dict_buffer != NULL && context->dict_size > 0) {
    nbytes = LZ4_decompress_safe_usingDict(input, output,
                                           (int)compressed_length, (int)maxout,
                                           (const char*)context->dict_buffer,
                                           (int)context->dict_size);
  } else {
    nbytes = LZ4_decompress_safe(input, output, (int)compressed_length, (int)maxout);
  }
  if (nbytes != (int)maxout) {
    return 0;
  }
  return (int)maxout;
}

#if defined(HAVE_ZLIB)
/* zlib is not very respectful with sharing name space with others.
 Fortunately, its names do not collide with those already in blosc. */
static int zlib_wrap_compress(const char* input, size_t input_length,
                              char* output, size_t maxout, int clevel) {
  int status;
#if defined(HAVE_ZLIB_NG) && ! defined(ZLIB_COMPAT)
  size_t cl = maxout;
  status = zng_compress2(
      (uint8_t*)output, &cl, (uint8_t*)input, input_length, clevel);
#else
  uLongf cl = (uLongf)maxout;
  status = compress2(
      (Bytef*)output, &cl, (Bytef*)input, (uLong)input_length, clevel);
#endif
  if (status != Z_OK) {
    return 0;
  }
  return (int)cl;
}

static int zlib_wrap_decompress(const char* input, size_t compressed_length,
                                char* output, size_t maxout) {
  int status;
#if defined(HAVE_ZLIB_NG) && ! defined(ZLIB_COMPAT)
  size_t ul = maxout;
  status = zng_uncompress(
      (uint8_t*)output, &ul, (uint8_t*)input, compressed_length);
#else
  uLongf ul = (uLongf)maxout;
  status = uncompress(
      (Bytef*)output, &ul, (Bytef*)input, (uLong)compressed_length);
#endif
  if (status != Z_OK) {
    return 0;
  }
  return (int)ul;
}
#endif /*  HAVE_ZLIB */


#if defined(HAVE_ZSTD)
static int zstd_wrap_compress(struct thread_context* thread_context,
                              const char* input, size_t input_length,
                              char* output, size_t maxout, int clevel) {
  size_t code;
  blosc2_context* context = thread_context->parent_context;

  clevel = (clevel < 9) ? clevel * 2 - 1 : ZSTD_maxCLevel();
  /* Make the level 8 close enough to maxCLevel */
  if (clevel == 8) clevel = ZSTD_maxCLevel() - 2;

  if (thread_context->zstd_cctx == NULL) {
    thread_context->zstd_cctx = ZSTD_createCCtx();
  }

  if (context->use_dict) {
    assert(context->dict_cdict != NULL);
    code = ZSTD_compress_usingCDict(
            thread_context->zstd_cctx, (void*)output, maxout, (void*)input,
            input_length, context->dict_cdict);
  } else {
    code = ZSTD_compressCCtx(thread_context->zstd_cctx,
        (void*)output, maxout, (void*)input, input_length, clevel);
  }
  if (ZSTD_isError(code) != ZSTD_error_no_error) {
    // Blosc will just memcpy this buffer
    return 0;
  }
  return (int)code;
}

static int zstd_wrap_decompress(struct thread_context* thread_context,
                                const char* input, size_t compressed_length,
                                char* output, size_t maxout) {
  size_t code;
  blosc2_context* context = thread_context->parent_context;

  if (thread_context->zstd_dctx == NULL) {
    thread_context->zstd_dctx = ZSTD_createDCtx();
  }

  if (context->use_dict) {
    assert(context->dict_ddict != NULL);
    code = ZSTD_decompress_usingDDict(
            thread_context->zstd_dctx, (void*)output, maxout, (void*)input,
            compressed_length, context->dict_ddict);
  } else {
    code = ZSTD_decompressDCtx(thread_context->zstd_dctx,
        (void*)output, maxout, (void*)input, compressed_length);
  }
  if (ZSTD_isError(code) != ZSTD_error_no_error) {
    BLOSC_TRACE_ERROR("Error in ZSTD decompression: '%s'.  Giving up.",
                      ZDICT_getErrorName(code));
    return 0;
  }
  return (int)code;
}
#endif /*  HAVE_ZSTD */

/* Compute acceleration for blosclz */
static int get_accel(const blosc2_context* context) {
  int clevel = context->clevel;

  if (context->compcode == BLOSC_LZ4) {
    /* This acceleration setting based on discussions held in:
     * https://groups.google.com/forum/#!topic/lz4c/zosy90P8MQw
     */
    return (10 - clevel);
  }
  return 1;
}


int do_nothing(uint8_t filter, char cmode) {
  if (cmode == 'c') {
    return (filter == BLOSC_NOFILTER);
  } else {
    // TRUNC_PREC do not have to be applied during decompression
    return ((filter == BLOSC_NOFILTER) || (filter == BLOSC_TRUNC_PREC));
  }
}


int next_filter(const uint8_t* filters, int current_filter, char cmode) {
  for (int i = current_filter - 1; i >= 0; i--) {
    if (!do_nothing(filters[i], cmode)) {
      return filters[i];
    }
  }
  return BLOSC_NOFILTER;
}


int last_filter(const uint8_t* filters, char cmode) {
  int last_index = -1;
  for (int i = BLOSC2_MAX_FILTERS - 1; i >= 0; i--) {
    if (!do_nothing(filters[i], cmode))  {
      last_index = i;
    }
  }
  return last_index;
}


/* Convert filter pipeline to filter flags */
static uint8_t filters_to_flags(const uint8_t* filters) {
  uint8_t flags = 0;

  for (int i = 0; i < BLOSC2_MAX_FILTERS; i++) {
    switch (filters[i]) {
      case BLOSC_SHUFFLE:
        flags |= BLOSC_DOSHUFFLE;
        break;
      case BLOSC_BITSHUFFLE:
        flags |= BLOSC_DOBITSHUFFLE;
        break;
      case BLOSC_DELTA:
        flags |= BLOSC_DODELTA;
        break;
      default :
        break;
    }
  }
  return flags;
}


/* Convert filter flags to filter pipeline */
static void flags_to_filters(const uint8_t flags, uint8_t* filters) {
  /* Initialize the filter pipeline */
  memset(filters, 0, BLOSC2_MAX_FILTERS);
  /* Fill the filter pipeline */
  if (flags & BLOSC_DOSHUFFLE)
    filters[BLOSC2_MAX_FILTERS - 1] = BLOSC_SHUFFLE;
  if (flags & BLOSC_DOBITSHUFFLE)
    filters[BLOSC2_MAX_FILTERS - 1] = BLOSC_BITSHUFFLE;
  if (flags & BLOSC_DODELTA)
    filters[BLOSC2_MAX_FILTERS - 2] = BLOSC_DELTA;
}


/* Get filter flags from header flags */
static uint8_t get_filter_flags(const uint8_t header_flags,
                                const int32_t typesize) {
  uint8_t flags = 0;

  if ((header_flags & BLOSC_DOSHUFFLE) && (typesize > 1)) {
    flags |= BLOSC_DOSHUFFLE;
  }
  if (header_flags & BLOSC_DOBITSHUFFLE) {
    flags |= BLOSC_DOBITSHUFFLE;
  }
  if (header_flags & BLOSC_DODELTA) {
    flags |= BLOSC_DODELTA;
  }
  if (header_flags & BLOSC_MEMCPYED) {
    flags |= BLOSC_MEMCPYED;
  }
  return flags;
}

typedef struct blosc_header_s {
  uint8_t version;
  uint8_t versionlz;
  uint8_t flags;
  uint8_t typesize;
  int32_t nbytes;
  int32_t blocksize;
  int32_t cbytes;
  // Extended Blosc2 header
  uint8_t filters[BLOSC2_MAX_FILTERS];
  uint8_t udcompcode;
  uint8_t compcode_meta;
  uint8_t filters_meta[BLOSC2_MAX_FILTERS];
  uint8_t blosc2_flags2;
  uint8_t blosc2_flags;
} blosc_header;


int read_chunk_header(const uint8_t* src, int32_t srcsize, bool extended_header, blosc_header* header)
{
  memset(header, 0, sizeof(blosc_header));

  if (srcsize < BLOSC_MIN_HEADER_LENGTH) {
    BLOSC_TRACE_ERROR("Not enough space to read Blosc header.");
    return BLOSC2_ERROR_READ_BUFFER;
  }

  memcpy(header, src, BLOSC_MIN_HEADER_LENGTH);

  bool little_endian = is_little_endian();

  if (!little_endian) {
    header->nbytes = bswap32_(header->nbytes);
    header->blocksize = bswap32_(header->blocksize);
    header->cbytes = bswap32_(header->cbytes);
  }

  if (header->cbytes < BLOSC_MIN_HEADER_LENGTH) {
    BLOSC_TRACE_ERROR("`cbytes` is too small to read min header.");
    return BLOSC2_ERROR_INVALID_HEADER;
  }
  if (header->blocksize <= 0) {
    BLOSC_TRACE_ERROR("`blocksize` is zero");
    return BLOSC2_ERROR_INVALID_HEADER;
  }
  if (header->blocksize > BLOSC2_MAXBLOCKSIZE) {
    BLOSC_TRACE_ERROR("`blocksize` greater than maximum allowed");
    return BLOSC2_ERROR_INVALID_HEADER;
  }
  if (header->typesize == 0) {
    BLOSC_TRACE_ERROR("`typesize` is zero.");
    return BLOSC2_ERROR_INVALID_HEADER;
  }

  /* Read extended header if it is wanted */
  if ((extended_header) && (header->flags & BLOSC_DOSHUFFLE) && (header->flags & BLOSC_DOBITSHUFFLE)) {
    if (header->cbytes < BLOSC_EXTENDED_HEADER_LENGTH) {
      BLOSC_TRACE_ERROR("`cbytes` is too small to read extended header.");
      return BLOSC2_ERROR_INVALID_HEADER;
    }
    if (srcsize < BLOSC_EXTENDED_HEADER_LENGTH) {
      BLOSC_TRACE_ERROR("Not enough space to read Blosc extended header.");
      return BLOSC2_ERROR_READ_BUFFER;
    }

    memcpy((uint8_t *)header + BLOSC_MIN_HEADER_LENGTH, src + BLOSC_MIN_HEADER_LENGTH,
      BLOSC_EXTENDED_HEADER_LENGTH - BLOSC_MIN_HEADER_LENGTH);

    if ((header->blosc2_flags2 & BLOSC2_VL_BLOCKS) && (header->blosc2_flags != 0)) {
      int32_t special_type = (header->blosc2_flags >> 4) & BLOSC2_SPECIAL_MASK;
      if (special_type != 0) {
        BLOSC_TRACE_ERROR("VL-block chunks cannot use special chunk encodings.");
        return BLOSC2_ERROR_INVALID_HEADER;
      }
    }

    int32_t special_type = (header->blosc2_flags >> 4) & BLOSC2_SPECIAL_MASK;
    if (special_type != 0) {
      if (special_type == BLOSC2_SPECIAL_VALUE) {
        // In this case, the actual type size must be derived from the cbytes
        int32_t typesize = header->cbytes - BLOSC_EXTENDED_HEADER_LENGTH;
        if (typesize <= 0) {
          BLOSC_TRACE_ERROR("`typesize` is zero or negative");
          return BLOSC2_ERROR_INVALID_HEADER;
        }
        if (typesize > BLOSC2_MAXTYPESIZE) {
          BLOSC_TRACE_ERROR("`typesize` is greater than maximum allowed");
          return BLOSC2_ERROR_INVALID_HEADER;
        }
        if (typesize > header->nbytes) {
          BLOSC_TRACE_ERROR("`typesize` is greater than `nbytes`");
          return BLOSC2_ERROR_INVALID_HEADER;
        }
        if (header->nbytes % typesize != 0) {
          BLOSC_TRACE_ERROR("`nbytes` is not a multiple of typesize");
          return BLOSC2_ERROR_INVALID_HEADER;
        }
      }
      else {
        // All-zero chunks fill with memset, which works regardless of element alignment.
        if (special_type != BLOSC2_SPECIAL_ZERO
            && header->nbytes % header->typesize != 0) {
          BLOSC_TRACE_ERROR("`nbytes` is not a multiple of typesize");
          return BLOSC2_ERROR_INVALID_HEADER;
        }
      }
    }
    // The number of filters depends on the version of the header. Blosc2 alpha series
    // did not initialize filters to zero beyond the max supported.
    if (header->version == BLOSC2_VERSION_FORMAT_ALPHA) {
      header->filters[5] = 0;
      header->filters_meta[5] = 0;
    }
  }
  else {
    flags_to_filters(header->flags, header->filters);
  }
  if (header->version > BLOSC2_VERSION_FORMAT) {
    /* Version 7 is the highest chunk format version; a higher version means
       structural changes that this library cannot parse. */
    return BLOSC2_ERROR_VERSION_SUPPORT;
  }
  if (header->version >= BLOSC2_VERSION_FORMAT_STABLE &&
      (header->blosc2_flags2 & (uint8_t)~BLOSC2_FLAGS2_KNOWN) != 0) {
    /* Unknown optional feature bits in blosc2_flags2. */
    return BLOSC2_ERROR_VERSION_SUPPORT;
  }
  if ((header->blosc2_flags2 & BLOSC2_VL_BLOCKS) != 0 &&
      (header->flags & (uint8_t)BLOSC_MEMCPYED) != 0) {
    BLOSC_TRACE_ERROR("VL-block chunks cannot be memcpyed.");
    return BLOSC2_ERROR_INVALID_HEADER;
  }
  if ((header->blosc2_flags2 & BLOSC2_VL_BLOCKS) == 0 &&
      header->nbytes > 0 && header->blocksize > header->nbytes) {
    header->blocksize = header->nbytes;
  }
  return 0;
}

static inline void blosc2_calculate_blocks(blosc2_context* context) {
  /* Compute number of blocks in buffer */
  context->nblocks = context->sourcesize / context->blocksize;
  context->leftover = context->sourcesize % context->blocksize;
  context->nblocks = (context->leftover > 0) ?
                     (context->nblocks + 1) : context->nblocks;
}

/* Helper for chained bspan reconstruction: sort (bstart, logical_index) pairs by
   bstart.  The struct form keeps the comparator free of context, so setups running
   concurrently on different chunks (sparse workers, user threads with their own
   dctxs) cannot interfere through shared state. */
typedef struct { int32_t bstart; int32_t idx; } chain_bstart_entry_t;
static int cmp_chain_bstart(const void *a, const void *b) {
  int32_t ba = ((const chain_bstart_entry_t *)a)->bstart;
  int32_t bb = ((const chain_bstart_entry_t *)b)->bstart;
  return (ba > bb) - (ba < bb);
}


static int blosc2_initialize_context_from_header(blosc2_context* context, blosc_header* header) {
  context->header_flags = header->flags;
  context->typesize = header->typesize;
  context->sourcesize = header->nbytes;
  context->header_blocksize = header->blocksize;
  context->blocksize = header->blocksize;
  context->blosc2_flags2 = header->blosc2_flags2;
  context->blosc2_flags = header->blosc2_flags;
  context->compcode = header->flags >> 5;
  if (context->compcode == BLOSC_UDCODEC_FORMAT) {
    context->compcode = header->udcompcode;
  }
  /* The codec named by the chunk header must be a compressor: codecs that declare
     expansion are honored only as the outer codec of a chain (compcode2). */
  if (find_codec_max_expansion(context->compcode) > 0) {
    BLOSC_TRACE_ERROR("Codec %d declares expansion and cannot decode as the inner codec.",
                      context->compcode);
    return BLOSC2_ERROR_CODEC_PARAM;
  }
  if ((context->blosc2_flags2 & BLOSC2_CHAINED) != 0 &&
      ((header->blosc2_flags >> 4) & BLOSC2_SPECIAL_MASK) != 0) {
    /* A chained chunk is wrapped by the outer codec; a special value would be
       materialized without ever invoking it (leaking the plaintext). */
    return BLOSC2_ERROR_CODEC_EXPANSION;
  }
  if ((context->blosc2_flags2 & BLOSC2_CHAINED) != 0 &&
      (header->flags & BLOSC_MEMCPYED)) {
    /* A chained chunk must go through the outer codec; a memcpy'ed chunk stores plaintext. */
    return BLOSC2_ERROR_CODEC_EXPANSION;
  }
  if (context->blosc2_flags2 & BLOSC2_VL_BLOCKS) {
    context->nblocks = header->blocksize;
    context->leftover = 0;
    context->blocksize = 0;
  }
  else {
    blosc2_calculate_blocks(context);
  }

  bool is_lazy = false;
  if ((context->header_flags & BLOSC_DOSHUFFLE) &&
      (context->header_flags & BLOSC_DOBITSHUFFLE)) {
    /* Extended header */
    context->header_overhead = BLOSC_EXTENDED_HEADER_LENGTH;

    memcpy(context->filters, header->filters, BLOSC2_MAX_FILTERS);
    memcpy(context->filters_meta, header->filters_meta, BLOSC2_MAX_FILTERS);
    context->compcode_meta = header->compcode_meta;

    context->filter_flags = filters_to_flags(header->filters);
    context->special_type = (header->blosc2_flags >> 4) & BLOSC2_SPECIAL_MASK;

    is_lazy = (context->blosc2_flags & 0x08u);
  }
  else {
    context->header_overhead = BLOSC_MIN_HEADER_LENGTH;
    context->filter_flags = get_filter_flags(context->header_flags, context->typesize);
    flags_to_filters(context->header_flags, context->filters);
  }

  // Some checks for malformed headers
  if (!is_lazy && header->cbytes > context->srcsize) {
    return BLOSC2_ERROR_INVALID_HEADER;
  }

  if ((header->blosc2_flags2 & BLOSC2_CHAINED) != 0 &&
      (header->blosc2_flags2 & BLOSC2_VL_BLOCKS) == 0 && !is_lazy &&
      context->nblocks > 0 && context->src != NULL) {
    /* Calculate context->bspans: the outer-codec byte span of every block, indexed
       by block number, which the chunk does not store.  Threaded writers emit blocks
       in completion order, so each span comes from the sorted bstarts: a block's
       end is the next region's start, and the last region ends at cbytes.  The walk
       rejects any tiling that does not cover the block area exactly.  Done at
       header-parse time (rather than in initialize_context_decompression) because
       every decode path that reaches blosc_d goes through this function, including
       the minimal getitem and block-decode setups; special/memcpy'ed pairings were
       refused above, and lazy chunks carry their spans in the trailer. */
    free(context->bspans);
    context->bspans = NULL;
    const int32_t* bstarts_p = (const int32_t*)(context->src + context->header_overhead);
    int32_t bstarts_end = context->header_overhead + 4 * context->nblocks;
    if (context->srcsize < bstarts_end || bstarts_end > header->cbytes) {
      return BLOSC2_ERROR_INVALID_HEADER;
    }
    context->bspans = malloc((size_t)context->nblocks * sizeof(int32_t));
    BLOSC_ERROR_NULL(context->bspans, BLOSC2_ERROR_MEMORY_ALLOC);
    chain_bstart_entry_t* entries = malloc((size_t)context->nblocks * sizeof(chain_bstart_entry_t));
    if (entries == NULL) {
      free(context->bspans);
      context->bspans = NULL;
      return BLOSC2_ERROR_MEMORY_ALLOC;
    }
    for (int32_t i = 0; i < context->nblocks; i++) {
      entries[i].bstart = sw32_(bstarts_p + i);
      entries[i].idx = i;
    }
    qsort(entries, (size_t)context->nblocks, sizeof(chain_bstart_entry_t), cmp_chain_bstart);
    for (int32_t k = 0; k < context->nblocks; k++) {
      int32_t i = entries[k].idx;
      int32_t start = entries[k].bstart;
      int32_t end = (k + 1 < context->nblocks) ? entries[k + 1].bstart
                                              : header->cbytes;
      if ((k == 0 && start != bstarts_end) || start < bstarts_end ||
          end <= start || end > header->cbytes) {
        BLOSC_TRACE_ERROR("Invalid block tiling in chained chunk.");
        free(entries);
        free(context->bspans);
        context->bspans = NULL;
        return BLOSC2_ERROR_INVALID_HEADER;
      }
      context->bspans[i] = end - start;
    }
    free(entries);
  }

  return 0;
}


int fill_filter(blosc2_filter *filter) {
  char libpath[PATH_MAX];
  void *lib = load_lib(filter->name, libpath);
  if(lib == NULL) {
    BLOSC_TRACE_ERROR("Error while loading the library");
    return BLOSC2_ERROR_FAILURE;
  }

  filter_info *info = dlsym(lib, "info");
  filter->forward = dlsym(lib, info->forward);
  filter->backward = dlsym(lib, info->backward);

  if (filter->forward == NULL || filter->backward == NULL){
    BLOSC_TRACE_ERROR("Wrong library loaded");
    dlclose(lib);
    return BLOSC2_ERROR_FAILURE;
  }

  return BLOSC2_ERROR_SUCCESS;
}


int fill_codec(blosc2_codec *codec) {
  char libpath[PATH_MAX];
  void *lib = load_lib(codec->compname, libpath);
  if(lib == NULL) {
    BLOSC_TRACE_ERROR("Error while loading the library for codec `%s`", codec->compname);
    return BLOSC2_ERROR_FAILURE;
  }

  codec_info *info = dlsym(lib, "info");
  if (info == NULL) {
    BLOSC_TRACE_ERROR("`info` symbol cannot be loaded from plugin `%s`", codec->compname);
    dlclose(lib);
    return BLOSC2_ERROR_FAILURE;
  }
  codec->encoder = dlsym(lib, info->encoder);
  codec->decoder = dlsym(lib, info->decoder);

  if (codec->encoder == NULL || codec->decoder == NULL) {
    BLOSC_TRACE_ERROR("encoder or decoder cannot be loaded from plugin `%s`", codec->compname);
    dlclose(lib);
    return BLOSC2_ERROR_FAILURE;
  }

  /* If ever add .free function in future for codec params
  codecparams_info *info2 = dlsym(lib, "info2");
  if (info2 != NULL) {
    // New plugin (e.g. openzl) with free function for codec_params defined
    // will be used when destroying context in blosc2_free_ctx
      codec->free = dlsym(lib, info2->free);
  }
  else{
    codec->free = NULL;
  }
  */

  return BLOSC2_ERROR_SUCCESS;
}


int fill_tuner(blosc2_tuner *tuner) {
  char libpath[PATH_MAX] = {0};
  void *lib = load_lib(tuner->name, libpath);
  if(lib == NULL) {
    BLOSC_TRACE_ERROR("Error while loading the library");
    return BLOSC2_ERROR_FAILURE;
  }

  tuner_info *info = dlsym(lib, "info");
  tuner->init = dlsym(lib, info->init);
  tuner->update = dlsym(lib, info->update);
  tuner->next_blocksize = dlsym(lib, info->next_blocksize);
  tuner->free = dlsym(lib, info->free);
  tuner->next_cparams = dlsym(lib, info->next_cparams);

  if (tuner->init == NULL || tuner->update == NULL || tuner->next_blocksize == NULL || tuner->free == NULL
      || tuner->next_cparams == NULL){
    BLOSC_TRACE_ERROR("Wrong library loaded");
    dlclose(lib);
    return BLOSC2_ERROR_FAILURE;
  }

  return BLOSC2_ERROR_SUCCESS;
}


static int blosc2_initialize_header_from_context(blosc2_context* context, blosc_header* header, bool extended_header) {
  int32_t header_blocksize = (int32_t)(context->header_blocksize > 0 ? context->header_blocksize : context->blocksize);
  if ((context->blosc2_flags2 & BLOSC2_VL_BLOCKS) == 0 &&
      context->sourcesize > 0 && header_blocksize > context->sourcesize) {
    header_blocksize = (int32_t)context->sourcesize;
  }
  memset(header, 0, sizeof(blosc_header));

  header->version = (context->blosc2_flags2 & (uint8_t)~BLOSC2_VL_BLOCKS) ? BLOSC2_VERSION_FORMAT_FLAGS :
                    (context->blosc2_flags2 & BLOSC2_VL_BLOCKS) ? BLOSC2_VERSION_FORMAT_VL_BLOCKS :
                    BLOSC2_VERSION_FORMAT_STABLE;
  header->versionlz = compcode_to_compversion(context->compcode);
  header->flags = context->header_flags;
  header->typesize = (uint8_t)context->typesize;
  header->nbytes = (int32_t)context->sourcesize;
  header->blocksize = header_blocksize;

  int little_endian = is_little_endian();
  if (!little_endian) {
    header->nbytes = bswap32_(header->nbytes);
    header->blocksize = bswap32_(header->blocksize);
    // cbytes written after compression
  }

  if (extended_header) {
    /* Store filter pipeline info at the end of the header */
    for (int i = 0; i < BLOSC2_MAX_FILTERS; i++) {
      header->filters[i] = context->filters[i];
      header->filters_meta[i] = context->filters_meta[i];
    }
    header->udcompcode = context->compcode;
    header->compcode_meta = context->compcode_meta;
    header->blosc2_flags2 = context->blosc2_flags2;

    if (!little_endian) {
      header->blosc2_flags |= BLOSC2_BIGENDIAN;
    }
    if (context->use_dict) {
      header->blosc2_flags |= BLOSC2_USEDICT;
    }
    if (context->blosc2_flags & BLOSC2_INSTR_CODEC) {
      header->blosc2_flags |= BLOSC2_INSTR_CODEC;
    }
  }

  return 0;
}

void _cycle_buffers(uint8_t **src, uint8_t **dest, uint8_t **tmp) {
  uint8_t *tmp2 = *src;
  *src = *dest;
  *dest = *tmp;
  *tmp = tmp2;
}

uint8_t* pipeline_forward(struct thread_context* thread_context, const int32_t bsize,
                          const uint8_t* src, const int32_t offset,
                          uint8_t* dest, uint8_t* tmp) {
  blosc2_context* context = thread_context->parent_context;
  uint8_t* _src = (uint8_t*)src + offset;
  uint8_t* _tmp = tmp;
  uint8_t* _dest = dest;
  int32_t typesize = context->typesize;
  uint8_t* filters = context->filters;
  uint8_t* filters_meta = context->filters_meta;
  bool memcpyed = context->header_flags & (uint8_t)BLOSC_MEMCPYED;
  bool output_is_disposable = (context->preparams != NULL) ? context->preparams->output_is_disposable : false;

  /* Prefilter function */
  if (context->prefilter != NULL) {
    // Create new prefilter parameters for this block (must be private for each thread)
    blosc2_prefilter_params preparams;
    memcpy(&preparams, context->preparams, sizeof(preparams));
    // Calculate output_size based on number of elements and output typesize
    int32_t nelems = bsize / typesize;  // number of elements in the input block
    // If output_typesize is not set (0), default to input typesize (no type conversion)
    int32_t output_typesize_actual = (preparams.output_typesize > 0) ? preparams.output_typesize : typesize;
    int32_t output_size = nelems * output_typesize_actual;  // output size in bytes
    preparams.output_typesize = output_typesize_actual;  // ensure it's set
    /* Set unwritten values to zero */
    if (!output_is_disposable) {
      memset(_dest, 0, output_size);
    }
    preparams.input = _src;
    preparams.output = _dest;
    preparams.output_size = output_size;
    preparams.output_offset = offset;
    preparams.nblock = offset / context->blocksize;
    preparams.nchunk = context->schunk != NULL ? context->schunk->current_nchunk : -1;
    preparams.tid = thread_context->tid;
    preparams.ttmp = thread_context->tmp;
    preparams.ttmp_nbytes = thread_context->tmp_nbytes;
    preparams.ctx = context;
    preparams.output_is_disposable = output_is_disposable;

    if (context->prefilter(&preparams) != 0) {
      if (output_is_disposable) {
        // Output is going to be discarded; no more filters are required
        BLOSC_TRACE_INFO("Output is disposable");
        return _dest;
      }
      BLOSC_TRACE_ERROR("Execution of prefilter function failed");
      return NULL;
    }

    if (memcpyed) {
      // No more filters are required
      return _dest;
    }
    _cycle_buffers(&_src, &_dest, &_tmp);
  }

  /* Process the filter pipeline */
  for (int i = 0; i < BLOSC2_MAX_FILTERS; i++) {
    int rc = BLOSC2_ERROR_SUCCESS;
    if (filters[i] <= BLOSC2_DEFINED_FILTERS_STOP) {
      switch (filters[i]) {
        case BLOSC_SHUFFLE:
          // if filters_meta is different to 0, interpret it as grouped bytes to shuffle
          blosc2_shuffle(filters_meta[i] == 0 ? typesize : filters_meta[i], bsize, _src, _dest);
          break;
        case BLOSC_BITSHUFFLE:
          if (blosc2_bitshuffle(typesize, bsize, _src, _dest) < 0) {
            return NULL;
          }
          break;
        case BLOSC_DELTA:
          delta_encoder(offset == 0 ? _src : src, offset, bsize, typesize, _src, _dest);
          break;
        case BLOSC_TRUNC_PREC:
          if (truncate_precision(filters_meta[i], typesize, bsize, _src, _dest) < 0) {
            return NULL;
          }
          break;
        default:
          if (filters[i] != BLOSC_NOFILTER) {
            BLOSC_TRACE_ERROR("Filter %d not handled during compression\n", filters[i]);
            return NULL;
          }
      }
    }
    else {
      // Look for the filters_meta in user filters and run it
      for (uint64_t j = 0; j < g_nfilters; ++j) {
        if (g_filters[j].id == filters[i]) {
          if (g_filters[j].forward == NULL) {
            // Dynamically load library
            if (fill_filter(&g_filters[j]) < 0) {
              BLOSC_TRACE_ERROR("Could not load filter %d\n", g_filters[j].id);
              return NULL;
            }
          }
          if (g_filters[j].forward != NULL) {
            blosc2_cparams cparams;
            blosc2_ctx_get_cparams(context, &cparams);
            rc = g_filters[j].forward(_src, _dest, bsize, filters_meta[i], &cparams, g_filters[j].id);
          } else {
            BLOSC_TRACE_ERROR("Forward function is NULL");
            return NULL;
          }
          if (rc != BLOSC2_ERROR_SUCCESS) {
            BLOSC_TRACE_ERROR("User-defined filter %d failed during compression\n", filters[i]);
            return NULL;
          }
          goto urfiltersuccess;
        }
      }
      BLOSC_TRACE_ERROR("User-defined filter %d not found during compression\n", filters[i]);
      return NULL;

      urfiltersuccess:;

    }

    // Cycle buffers when required
    if (filters[i] != BLOSC_NOFILTER) {
      _cycle_buffers(&_src, &_dest, &_tmp);
    }
  }
  return _src;
}


// Optimized version for detecting runs.  It compares 8 bytes values wherever possible.
static bool get_run(const uint8_t* ip, const uint8_t* ip_bound) {
  uint8_t x = *ip;
  int64_t value, value2;
  /* Broadcast the value for every byte in a 64-bit register */
  memset(&value, x, 8);
  while (ip < (ip_bound - 8)) {
#if defined(BLOSC_STRICT_ALIGN)
    memcpy(&value2, ip, 8);
#else
    value2 = *(int64_t*)ip;
#endif
    if (value != value2) {
      // Values differ.  We don't have a run.
      return false;
    }
    else {
      ip += 8;
    }
  }
  /* Look into the remainder */
  while ((ip < ip_bound) && (*ip == x)) ip++;
  return ip == ip_bound ? true : false;
}


/* Shuffle & compress a single block */
/* Worst-case size of the per-thread scratch for one block: the block's inner
   content (block data plus a length prefix per stream) plus the outer codec's
   declared expansion when a chain is active.  The inner codec must never expand. */
static int32_t scratch_ebsize(blosc2_context* context, int32_t blocksize) {
  int32_t typesize = context != NULL ? context->typesize : 0;
  int32_t chain_expansion = context != NULL ? context->codec2_max_expansion : 0;
  return blocksize + typesize * (int32_t)sizeof(int32_t) + chain_expansion;
}


/* Feed the complete inner bytes of one block through the outer codec (the second codec
   of a chain).  Returns the outer cbytes, the codec's (negative) error,
   BLOSC2_ERROR_CODEC_PARAM when the outer codec lacks the extended encoder2 callback
   (the chain dispatch never falls back to the legacy one), or
   BLOSC2_ERROR_CODEC_SUPPORT when the outer codec is not registered. */
static int32_t blosc2_chain_encode(blosc2_context* context, const uint8_t* input, int32_t input_len,
                                   uint8_t* output, int32_t output_len, int32_t nblock) {
  for (int i = 0; i < g_ncodecs; ++i) {
    if (g_codecs[i].compcode == context->compcode2) {
      if (g_codecs[i].encoder == NULL && g_codecs[i].encoder2 == NULL) {
        // Dynamically load codec plugin
        if (fill_codec(&g_codecs[i]) < 0) {
          BLOSC_TRACE_ERROR("Could not load codec %d.", g_codecs[i].compcode);
          return BLOSC2_ERROR_CODEC_SUPPORT;
        }
      }
      if (g_codecs[i].encoder2 == NULL) {
        /* The outer slot is reserved for encryption codecs, which need the stream
           coordinates to derive their nonces; the legacy callback carries none. */
        BLOSC_TRACE_ERROR("Outer codec %d does not implement the extended encoder2 callback",
                          g_codecs[i].compcode);
        return BLOSC2_ERROR_CODEC_PARAM;
      }
      blosc2_cparams cparams;
      blosc2_ctx_get_cparams(context, &cparams);
      blosc2_codec_params params;
      params.input = input;
      params.input_len = input_len;
      params.output = output;
      params.output_len = output_len;
      params.meta = 0;  // the chain carries no per-call meta; outer params (e.g. keys) arrive with the decryption parameters
      params.cparams = &cparams;
      params.dparams = NULL;
      params.chunk = context->src;
      params.nchunk = context->schunk != NULL ? context->schunk->current_nchunk : -1;
      params.nblock = nblock;
      params.nstream = 0;  // the outer codec wraps the whole block, not a stream inside it
      return g_codecs[i].encoder2(&params);
    }
  }
  BLOSC_TRACE_ERROR("Outer codec %d not found during chained compression", context->compcode2);
  return BLOSC2_ERROR_CODEC_SUPPORT;
}


/* Decode one block's span (the outer codec's output) back into the block's inner
   bytes, mirroring blosc2_chain_encode.  Returns the inner byte count, the codec's
   (negative) error, BLOSC2_ERROR_CODEC_PARAM when the outer codec lacks the extended
   decoder2 callback (the chain dispatch never falls back to the legacy one), or
   BLOSC2_ERROR_CODEC_SUPPORT when the outer codec is not registered. */
static int32_t blosc2_chain_decode(blosc2_context* context, const uint8_t* input, int32_t input_len,
                                   uint8_t* output, int32_t output_len, int32_t nblock) {
  for (int i = 0; i < g_ncodecs; ++i) {
    if (g_codecs[i].compcode == context->compcode2) {
      if (g_codecs[i].decoder == NULL && g_codecs[i].decoder2 == NULL) {
        // Dynamically load codec plugin
        if (fill_codec(&g_codecs[i]) < 0) {
          BLOSC_TRACE_ERROR("Could not load codec %d.", g_codecs[i].compcode);
          return BLOSC2_ERROR_CODEC_SUPPORT;
        }
      }
      if (g_codecs[i].decoder2 == NULL) {
        /* The outer slot is reserved for encryption codecs, which authenticate every
           block against its stream coordinates; the legacy callback carries none. */
        BLOSC_TRACE_ERROR("Outer codec %d does not implement the extended decoder2 callback",
                          g_codecs[i].compcode);
        return BLOSC2_ERROR_CODEC_PARAM;
      }
      blosc2_dparams dparams;
      blosc2_ctx_get_dparams(context, &dparams);
      blosc2_codec_params params;
      params.input = input;
      params.input_len = input_len;
      params.output = output;
      params.output_len = output_len;
      params.meta = 0;  // see blosc2_chain_encode
      params.cparams = NULL;
      params.dparams = &dparams;
      params.chunk = context->src;
      params.nchunk = context->schunk != NULL ? context->schunk->current_nchunk : -1;
      params.nblock = nblock;
      params.nstream = 0;  // the outer codec wraps the whole block, not a stream inside it
      return g_codecs[i].decoder2(&params);
    }
  }
  BLOSC_TRACE_ERROR("Outer codec %d not found during chained decompression", context->compcode2);
  return BLOSC2_ERROR_CODEC_SUPPORT;
}


static int blosc_c(struct thread_context* thread_context, int32_t bsize,
                   int32_t leftoverblock, int32_t nblock, int32_t ntbytes, int32_t destsize,
                   const uint8_t* src, const int32_t offset, uint8_t* dest,
                   uint8_t* tmp, uint8_t* tmp2) {
  blosc2_context* context = thread_context->parent_context;
  int dont_split = (context->header_flags & 0x10) >> 4;
  bool vlblocks = (context->blosc2_flags2 & BLOSC2_VL_BLOCKS) != 0;
  int dict_training = context->use_dict && context->dict_cdict == NULL;
  int32_t j, neblock, nstreams;
  int32_t cbytes;                   /* number of compressed bytes in split */
  int32_t ctbytes = 0;              /* number of compressed bytes in block */
  int32_t maxout;
  int32_t typesize = context->typesize;
  bool output_is_disposable = (context->preparams != NULL) ? context->preparams->output_is_disposable : false;
  const char* compname;
  int accel;
  const uint8_t* _src;
  uint8_t *_tmp = tmp, *_tmp2 = tmp2;
  int last_filter_index = last_filter(context->filters, 'c');
  bool memcpyed = context->header_flags & (uint8_t)BLOSC_MEMCPYED;
  bool instr_codec = context->blosc2_flags & BLOSC2_INSTR_CODEC;
  blosc_timestamp_t last, current;
  float filter_time = 0.f;

  bool chain_active = context->compcode2 != 0;
  if (chain_active && (vlblocks || instr_codec || context->use_dict)) {
    /* Chained dispatch does not combine (yet) with variable-length blocks, instrumented codecs or dictionaries. */
    return BLOSC2_ERROR_CODEC_PARAM;
  }
  uint8_t* block_dest = dest;          /* block's final location (used by the chain's phase 2) */
  int32_t block_space = destsize - ntbytes;  /* room left for this block there */

  if (instr_codec) {
    blosc_set_timestamp(&last);
  }

  // See whether we have a run here
  if (last_filter_index >= 0 || context->prefilter != NULL) {
    /* Apply the filter pipeline just for the prefilter */
    if (memcpyed && context->prefilter != NULL) {
      // We only need the prefilter output
      _src = pipeline_forward(thread_context, bsize, src, offset, dest, _tmp2);
      if (_src == NULL) {
        return BLOSC2_ERROR_FILTER_PIPELINE;
      }
      return bsize;
    }
    /* Apply regular filter pipeline */
    _src = pipeline_forward(thread_context, bsize, src, offset, _tmp, _tmp2);
    if (_src == NULL) {
      return BLOSC2_ERROR_FILTER_PIPELINE;
    }
  } else {
    _src = src + offset;
  }

  if (instr_codec) {
    blosc_set_timestamp(&current);
    filter_time = (float) blosc_elapsed_secs(last, current);
    last = current;
  }

  assert(context->clevel > 0);

  /* Calculate acceleration for different compressors */
  accel = get_accel(context);

  /* The number of compressed data streams for this block */
  if (!dont_split && !leftoverblock && !dict_training) {
    nstreams = (int32_t)typesize;
  }
  else {
    nstreams = 1;
  }
  neblock = bsize / nstreams;
  for (j = 0; j < nstreams; j++) {
    if (instr_codec) {
      blosc_set_timestamp(&last);
    }
    if (!dict_training) {
      dest += sizeof(int32_t);
      ntbytes += sizeof(int32_t);
      ctbytes += sizeof(int32_t);

      if (!vlblocks && context->header_overhead == BLOSC_EXTENDED_HEADER_LENGTH && output_is_disposable) {
        // Simulate a run of 0s
        BLOSC_TRACE_INFO("Output is disposable, simulating a run of 0s");
        memset(dest - 4, 0, sizeof(int32_t));
        continue;
      }

      const uint8_t *ip = (uint8_t *) _src + j * neblock;
      const uint8_t *ipbound = (uint8_t *) _src + (j + 1) * neblock;

      if (!vlblocks && context->header_overhead == BLOSC_EXTENDED_HEADER_LENGTH && get_run(ip, ipbound)) {
        // A run
        int32_t value = _src[j * neblock];
        if (ntbytes > destsize) {
          return 0;    /* Non-compressible data */
        }

        if (instr_codec) {
          blosc_set_timestamp(&current);
          int32_t instr_size = sizeof(blosc2_instr);
          ntbytes += instr_size;
          ctbytes += instr_size;
          if (ntbytes > destsize) {
            return 0;    /* Non-compressible data */
          }
          _sw32(dest - 4, instr_size);
          blosc2_instr *desti = (blosc2_instr *)dest;
          memset(desti, 0, sizeof(blosc2_instr));
          // Special values have an overhead of about 1 int32
          int32_t ssize = value == 0 ? sizeof(int32_t) : sizeof(int32_t) + 1;
          desti->cratio = (float) neblock / (float) ssize;
          float ctime = (float) blosc_elapsed_secs(last, current);
          desti->cspeed = (float) neblock / ctime;
          desti->filter_speed = (float) neblock / filter_time;
          desti->flags[0] = 1;    // mark a runlen
          dest += instr_size;
          continue;
        }

        // Encode the repeated byte in the first (LSB) byte of the length of the split.
        _sw32(dest - 4, -value);    // write the value in two's complement
        if (value > 0) {
          // Mark encoding as a run-length (== 0 is always a 0's run)
          ntbytes += 1;
          ctbytes += 1;
          if (ntbytes > destsize) {
            return 0;    /* Non-compressible data */
          }
          // Set MSB bit (sign) to 1 (not really necessary here, but for demonstration purposes)
          // dest[-1] |= 0x80;
          dest[0] = 0x1;   // set run-length bit (0) in token
          dest += 1;
        }
        continue;
      }
    }

    maxout = neblock;
    if (ntbytes + maxout > destsize && !instr_codec) {
      /* avoid buffer * overrun */
      maxout = destsize - ntbytes;
      if (maxout <= 0) {
        return 0;                  /* non-compressible block */
      }
    }
    if (dict_training) {
      // We are in the build dict state, so don't compress
      // TODO: copy only a percentage for sampling
      memcpy(dest, _src + j * neblock, (unsigned int)neblock);
      cbytes = (int32_t)neblock;
    }
    else if (context->compcode == BLOSC_BLOSCLZ) {
      cbytes = blosclz_compress(context->clevel, _src + j * neblock,
                                (int)neblock, dest, maxout, context);
    }
    else if (context->compcode == BLOSC_LZ4) {
      cbytes = lz4_wrap_compress((char*)_src + j * neblock, (size_t)neblock,
                                 (char*)dest, (size_t)maxout, accel,
                                 thread_context);
    }
    else if (context->compcode == BLOSC_LZ4HC) {
      cbytes = lz4hc_wrap_compress((char*)_src + j * neblock, (size_t)neblock,
                                   (char*)dest, (size_t)maxout, context->clevel,
                                   thread_context);
    }
  #if defined(HAVE_ZLIB)
    else if (context->compcode == BLOSC_ZLIB) {
      cbytes = zlib_wrap_compress((char*)_src + j * neblock, (size_t)neblock,
                                  (char*)dest, (size_t)maxout, context->clevel);
    }
  #endif /* HAVE_ZLIB */
  #if defined(HAVE_ZSTD)
    else if (context->compcode == BLOSC_ZSTD) {
      cbytes = zstd_wrap_compress(thread_context,
                                  (char*)_src + j * neblock, (size_t)neblock,
                                  (char*)dest, (size_t)maxout, context->clevel);
    }
  #endif /* HAVE_ZSTD */
    else if (context->compcode > BLOSC2_DEFINED_CODECS_STOP) {
      for (int i = 0; i < g_ncodecs; ++i) {
        if (g_codecs[i].compcode == context->compcode) {
          if (g_codecs[i].encoder == NULL && g_codecs[i].encoder2 == NULL) {
            // Dynamically load codec plugin
            if (fill_codec(&g_codecs[i]) < 0) {
              BLOSC_TRACE_ERROR("Could not load codec %d.", g_codecs[i].compcode);
              return BLOSC2_ERROR_CODEC_SUPPORT;
            }
          }
          blosc2_cparams cparams;
          blosc2_ctx_get_cparams(context, &cparams);
          if (g_codecs[i].encoder2 != NULL) {
            blosc2_codec_params params;
            params.input = _src + j * neblock;
            params.input_len = neblock;
            params.output = dest;
            params.output_len = maxout;
            params.meta = context->compcode_meta;
            params.cparams = &cparams;
            params.dparams = NULL;
            params.chunk = context->src;
            params.nchunk = context->schunk != NULL ? context->schunk->current_nchunk : -1;
            params.nblock = nblock;
            params.nstream = j;
            cbytes = g_codecs[i].encoder2(&params);
          }
          else {
            cbytes = g_codecs[i].encoder(_src + j * neblock,
                                          neblock,
                                          dest,
                                          maxout,
                                          context->compcode_meta,
                                          &cparams,
                                          context->src);
          }
          goto urcodecsuccess;
        }
      }
      BLOSC_TRACE_ERROR("User-defined compressor codec %d not found during compression", context->compcode);
      return BLOSC2_ERROR_CODEC_SUPPORT;
    urcodecsuccess:
      ;
    } else {
      blosc2_compcode_to_compname(context->compcode, &compname);
      BLOSC_TRACE_ERROR("Blosc has not been compiled with '%s' compression support."
                        "Please use one having it.", compname);
      return BLOSC2_ERROR_CODEC_SUPPORT;
    }

    if (cbytes > maxout) {
      /* Buffer overrun caused by compression (should never happen) */
      return BLOSC2_ERROR_WRITE_BUFFER;
    }
    if (cbytes < 0) {
      /* cbytes should never be negative */
      return BLOSC2_ERROR_DATA;
    }
    if (cbytes == 0) {
      // When cbytes is 0, the compressor has not been able to compress anything
      cbytes = neblock;
    }

    if (instr_codec) {
      blosc_set_timestamp(&current);
      int32_t instr_size = sizeof(blosc2_instr);
      ntbytes += instr_size;
      ctbytes += instr_size;
      if (ntbytes > destsize) {
        return 0;    /* Non-compressible data */
      }
      _sw32(dest - 4, vlblocks ? neblock : instr_size);
      float ctime = (float)blosc_elapsed_secs(last, current);
      blosc2_instr *desti = (blosc2_instr *)dest;
      memset(desti, 0, sizeof(blosc2_instr));
      // cratio is computed having into account 1 additional int (csize)
      desti->cratio = (float)neblock / (float)(cbytes + sizeof(int32_t));
      desti->cspeed = (float)neblock / ctime;
      desti->filter_speed = (float) neblock / filter_time;
      dest += instr_size;
      continue;
    }

    if (!dict_training) {
      if (cbytes == neblock) {
        /* The compressor has been unable to compress data at all. */
        /* Before doing the copy, check that we are not running into a
           buffer overflow. */
        if ((ntbytes + neblock) > destsize) {
          return 0;    /* Non-compressible data */
        }
        memcpy(dest, _src + j * neblock, (unsigned int)neblock);
        cbytes = neblock;
      }
      _sw32(dest - 4, vlblocks ? neblock : cbytes);
    }
    dest += cbytes;
    ntbytes += cbytes;
    ctbytes += cbytes;
  }  /* Closes j < nstreams */

  if (chain_active) {
    /* Feed the complete inner block through the outer codec.  The inner bytes are at block_dest;
       the outer output lands in scratch first (it may exceed the inner size) and is moved into place. */
    int32_t scratch_cap = scratch_ebsize(context, bsize);
    int32_t outer_len = block_space < scratch_cap ? block_space : scratch_cap;
    if (outer_len <= 0) {
      /* No room for the wrapped block; never fall back to storing the inner bytes. */
      return BLOSC2_ERROR_CODEC_EXPANSION;
    }
    int32_t outer_cbytes = blosc2_chain_encode(context, block_dest, ctbytes, tmp, outer_len, nblock);
    if (outer_cbytes == 0) {
      /* The outer codec could not produce its output in the room given; a raw fallback would leak the inner block. */
      return BLOSC2_ERROR_CODEC_EXPANSION;
    }
    if (outer_cbytes < 0) {
      return outer_cbytes;
    }
    memcpy(block_dest, tmp, (unsigned int)outer_cbytes);
    return outer_cbytes;
  }

  return ctbytes;
}


/* Process the filter pipeline (decompression mode) */
int pipeline_backward(struct thread_context* thread_context, const int32_t bsize, uint8_t* dest,
                      const int32_t offset, uint8_t* src, uint8_t* tmp,
                      uint8_t* tmp2, int last_filter_index, int32_t nblock) {
  blosc2_context* context = thread_context->parent_context;
  int32_t typesize = context->typesize;
  uint8_t* filters = context->filters;
  uint8_t* filters_meta = context->filters_meta;
  uint8_t* _src = src;
  uint8_t* _dest = tmp;
  uint8_t* _tmp = tmp2;
  int errcode = 0;

  for (int i = BLOSC2_MAX_FILTERS - 1; i >= 0; i--) {
    // Delta filter requires the whole chunk ready
    int last_copy_filter = (last_filter_index == i) || (filters[i] == BLOSC_DELTA) ||
                           (next_filter(filters, i, 'd') == BLOSC_DELTA);
    if (last_copy_filter && context->postfilter == NULL &&
        (filters[i] == BLOSC_DELTA || _src != dest + offset)) {
      _dest = dest + offset;
    }
    int rc = BLOSC2_ERROR_SUCCESS;
    if (filters[i] <= BLOSC2_DEFINED_FILTERS_STOP) {
      switch (filters[i]) {
        case BLOSC_SHUFFLE:
        // if filters_meta is not 0, interpret as number of bytes to be grouped together for shuffle
          blosc2_unshuffle(filters_meta[i] == 0 ? typesize : filters_meta[i], bsize, _src, _dest);
          break;
        case BLOSC_BITSHUFFLE:
          if (bitunshuffle(typesize, bsize, _src, _dest, context->src[BLOSC2_CHUNK_VERSION]) < 0) {
            return BLOSC2_ERROR_FILTER_PIPELINE;
          }
          break;
        case BLOSC_DELTA:
          if (context->nthreads == 1) {
            /* Serial mode */
            delta_decoder(dest, offset, bsize, typesize, _dest);
          } else {
            struct blosc_job_group *job = context->job;
            blosc2_pthread_mutex_t *delta_mutex = job != NULL ? &job->delta_mutex : &context->delta_mutex;
            blosc2_pthread_cond_t *delta_cv = job != NULL ? &job->delta_cv : &context->delta_cv;
            int *dref_not_init = job != NULL ? &job->dref_not_init : &context->dref_not_init;
            /* Force the thread in charge of the block 0 to go first */
            blosc2_pthread_mutex_lock(delta_mutex);
            if (*dref_not_init) {
              if (offset != 0) {
                blosc2_pthread_cond_wait(delta_cv, delta_mutex);
              } else {
                delta_decoder(dest, offset, bsize, typesize, _dest);
                *dref_not_init = 0;
                blosc2_pthread_cond_broadcast(delta_cv);
              }
            }
            blosc2_pthread_mutex_unlock(delta_mutex);
            if (offset != 0) {
              delta_decoder(dest, offset, bsize, typesize, _dest);
            }
          }
          break;
        case BLOSC_TRUNC_PREC:
          // TRUNC_PREC filter does not need to be undone
          break;
        default:
          if (filters[i] != BLOSC_NOFILTER) {
            BLOSC_TRACE_ERROR("Filter %d not handled during decompression.",
                              filters[i]);
            errcode = -1;
          }
      }
    } else {
        // Look for the filters_meta in user filters and run it
        for (uint64_t j = 0; j < g_nfilters; ++j) {
          if (g_filters[j].id == filters[i]) {
            if (g_filters[j].backward == NULL) {
              // Dynamically load filter
              if (fill_filter(&g_filters[j]) < 0) {
                BLOSC_TRACE_ERROR("Could not load filter %d.", g_filters[j].id);
                return BLOSC2_ERROR_FILTER_PIPELINE;
              }
            }
            if (g_filters[j].backward != NULL) {
              blosc2_dparams dparams;
              blosc2_ctx_get_dparams(context, &dparams);
              rc = g_filters[j].backward(_src, _dest, bsize, filters_meta[i], &dparams, g_filters[j].id);
            } else {
              BLOSC_TRACE_ERROR("Backward function is NULL");
              return BLOSC2_ERROR_FILTER_PIPELINE;
            }
            if (rc != BLOSC2_ERROR_SUCCESS) {
              BLOSC_TRACE_ERROR("User-defined filter %d failed during decompression.", filters[i]);
              return rc;
            }
            goto urfiltersuccess;
          }
        }
      BLOSC_TRACE_ERROR("User-defined filter %d not found during decompression.", filters[i]);
      return BLOSC2_ERROR_FILTER_PIPELINE;
      urfiltersuccess:;
    }

    // Cycle buffers when required
    if ((filters[i] != BLOSC_NOFILTER) && (filters[i] != BLOSC_TRUNC_PREC)) {
      _cycle_buffers(&_src, &_dest, &_tmp);
    }
    if (last_filter_index == i) {
      break;
    }
  }

  if (context->postfilter == NULL && _src != dest + offset) {
    memcpy(dest + offset, _src, (unsigned int)bsize);
  }

  /* Postfilter function */
  if (context->postfilter != NULL) {
    // Create new postfilter parameters for this block (must be private for each thread)
    blosc2_postfilter_params postparams;
    memcpy(&postparams, context->postparams, sizeof(postparams));
    postparams.input = _src;
    postparams.output = dest + offset;
    postparams.size = bsize;
    postparams.typesize = typesize;
    postparams.offset = nblock * context->blocksize;
    postparams.nchunk = context->schunk != NULL ? context->schunk->current_nchunk : -1;
    postparams.nblock = nblock;
    postparams.tid = thread_context->tid;
    postparams.ttmp = thread_context->tmp;
    postparams.ttmp_nbytes = thread_context->tmp_nbytes;
    postparams.ctx = context;

    if (context->postfilter(&postparams) != 0) {
      BLOSC_TRACE_ERROR("Execution of postfilter function failed");
      return BLOSC2_ERROR_POSTFILTER;
    }
  }

  return errcode;
}


static int32_t set_nans(int32_t typesize, uint8_t* dest, int32_t destsize) {
  if (destsize % typesize != 0) {
    BLOSC_TRACE_ERROR("destsize can only be a multiple of typesize");
    BLOSC_ERROR(BLOSC2_ERROR_FAILURE);
  }
  int32_t nitems = destsize / typesize;
  if (nitems == 0) {
    return 0;
  }

  if (typesize == 4) {
    float* dest_ = (float*)dest;
    float val = nanf("");
    for (int i = 0; i < nitems; i++) {
      dest_[i] = val;
    }
    return nitems;
  }
  else if (typesize == 8) {
    double* dest_ = (double*)dest;
    double val = nan("");
    for (int i = 0; i < nitems; i++) {
      dest_[i] = val;
    }
    return nitems;
  }

  BLOSC_TRACE_ERROR("Unsupported typesize for NaN");
  return BLOSC2_ERROR_DATA;
}


static int32_t set_values(int32_t typesize, const uint8_t* src, uint8_t* dest, int32_t destsize) {
#if defined(BLOSC_STRICT_ALIGN)
  if (destsize % typesize != 0) {
    BLOSC_ERROR(BLOSC2_ERROR_FAILURE);
  }
  int32_t nitems = destsize / typesize;
  if (nitems == 0) {
    return 0;
  }
  for (int i = 0; i < nitems; i++) {
    memcpy(dest + i * typesize, src + BLOSC_EXTENDED_HEADER_LENGTH, typesize);
  }
#else
  if (destsize % typesize != 0) {
    BLOSC_ERROR(BLOSC2_ERROR_FAILURE);
  }
  int32_t nitems = destsize / typesize;
  if (nitems == 0) {
    return 0;
  }

  switch (typesize) {
    case 8: {
      int64_t val8 = ((int64_t*)(src + BLOSC_EXTENDED_HEADER_LENGTH))[0];
      int64_t* dest8 = (int64_t*)dest;
      for (int i = 0; i < nitems; i++) {
        dest8[i] = val8;
      }
      break;
    }
    case 4: {
      int32_t val4 = ((int32_t*)(src + BLOSC_EXTENDED_HEADER_LENGTH))[0];
      int32_t* dest4 = (int32_t*)dest;
      for (int i = 0; i < nitems; i++) {
        dest4[i] = val4;
      }
      break;
    }
    case 2: {
      int16_t val2 = ((int16_t*)(src + BLOSC_EXTENDED_HEADER_LENGTH))[0];
      int16_t* dest2 = (int16_t*)dest;
      for (int i = 0; i < nitems; i++) {
        dest2[i] = val2;
      }
      break;
    }
    case 1: {
      int8_t val1 = ((int8_t*)(src + BLOSC_EXTENDED_HEADER_LENGTH))[0];
      int8_t* dest1 = (int8_t*)dest;
      for (int i = 0; i < nitems; i++) {
        dest1[i] = val1;
      }
      break;
    }
    default:
      for (int i = 0; i < nitems; i++) {
        memcpy(dest + i * typesize, src + BLOSC_EXTENDED_HEADER_LENGTH, typesize);
      }
  }
#endif

  return nitems;
}


/* Decompress & unshuffle a single block */
static int blosc_d(
    struct thread_context* thread_context, int32_t bsize,
    int32_t leftoverblock, bool memcpyed, const uint8_t* src, int32_t srcsize, int32_t src_offset,
    int32_t nblock, uint8_t* dest, int32_t dest_offset, uint8_t* tmp, uint8_t* tmp2) {
  blosc2_context* context = thread_context->parent_context;
  uint8_t* filters = context->filters;
  uint8_t *tmp3 = thread_context->tmp4;
  bool vlblocks = (context->blosc2_flags2 & BLOSC2_VL_BLOCKS) != 0;
  int32_t compformat = (context->header_flags & (uint8_t)0xe0) >> 5u;
  int dont_split = (context->header_flags & 0x10) >> 4;
  int32_t chunk_nbytes;
  int32_t chunk_cbytes;
  int nstreams;
  int32_t neblock;
  int32_t nbytes;                /* number of decompressed bytes in split */
  int32_t cbytes;                /* number of compressed bytes in split */
  // int32_t ctbytes = 0;           /* number of compressed bytes in block */
  int32_t ntbytes = 0;           /* number of uncompressed bytes in block */
  uint8_t* _dest;
  int32_t typesize = context->typesize;
  bool instr_codec = context->blosc2_flags & BLOSC2_INSTR_CODEC;
  const char* compname;
  int rc;

  if (context->block_maskout != NULL && context->block_maskout[nblock]) {
    // Do not decompress, but act as if we successfully decompressed everything
    return bsize;
  }

  /* Agreement rule for chained chunks: the chunk's chained bit and the effective
     outer-codec identity must match (fail closed both ways).  The super-chunk's
     persisted claim wins when attached; otherwise the caller-supplied
     dparams.compcode2 applies. */
  int32_t compcode2_eff = (context->schunk != NULL && context->schunk->compcode2 != 0) ?
                          context->schunk->compcode2 : context->compcode2;
  bool chained_chunk = (context->blosc2_flags2 & BLOSC2_CHAINED) != 0;
  if (chained_chunk != (compcode2_eff != 0)) {
    BLOSC_TRACE_ERROR("Chained-bit/codec disagreement (chained bit %d, outer codec %d).",
                      (int)chained_chunk, compcode2_eff);
    return BLOSC2_ERROR_CODEC_PARAM;
  }

  rc = blosc2_cbuffer_sizes(src, &chunk_nbytes, &chunk_cbytes, NULL);
  if (rc < 0) {
    return rc;
  }
  if (context->special_type == BLOSC2_SPECIAL_VALUE) {
    // We need the actual typesize in this case, but it cannot be encoded in the header, so derive it from cbytes
    typesize = chunk_cbytes - context->header_overhead;
  }

  // In some situations (lazychunks) the context can arrive uninitialized
  // (but BITSHUFFLE needs it for accessing the format of the chunk)
  if (context->src == NULL) {
    context->src = src;
  }

  // Chunks with special values cannot be lazy
  bool is_lazy = ((context->header_overhead == BLOSC_EXTENDED_HEADER_LENGTH) &&
          (context->blosc2_flags & 0x08u) && !context->special_type);
  if (is_lazy) {
    // The chunk is on disk, so just lazily load the block
    if (context->schunk == NULL) {
      BLOSC_TRACE_ERROR("Lazy chunk needs an associated super-chunk.");
      return BLOSC2_ERROR_INVALID_PARAM;
    }
    if (context->schunk->frame == NULL) {
      BLOSC_TRACE_ERROR("Lazy chunk needs an associated frame.");
      return BLOSC2_ERROR_INVALID_PARAM;
    }
    blosc2_frame_s* frame = (blosc2_frame_s*)context->schunk->frame;
    size_t bstarts_nbytes;
    size_t trailer_offset;
    size_t block_csizes_nbytes;
    size_t trailer_meta_nbytes;
    size_t lazy_trailer_end;
    if (srcsize < 0 || context->nblocks < 0 ||
        !checked_mul_size((size_t)context->nblocks, sizeof(int32_t), &bstarts_nbytes) ||
        !checked_add_size((size_t)BLOSC_EXTENDED_HEADER_LENGTH, bstarts_nbytes, &trailer_offset) ||
        !checked_mul_size((size_t)context->nblocks, sizeof(int32_t), &block_csizes_nbytes) ||
        !checked_add_size(sizeof(int32_t) + sizeof(int64_t), block_csizes_nbytes, &trailer_meta_nbytes) ||
        !checked_add_size(trailer_offset, trailer_meta_nbytes, &lazy_trailer_end) ||
        (size_t)srcsize < lazy_trailer_end) {
      BLOSC_TRACE_ERROR("Lazy trailer exceeds source buffer.");
      return BLOSC2_ERROR_READ_BUFFER;
    }
    int32_t nchunk;
    int64_t chunk_offset;
    // The nchunk and the offset of the current chunk are in the trailer
    memcpy(&nchunk, src + trailer_offset, sizeof(nchunk));
    memcpy(&chunk_offset, src + trailer_offset + sizeof(int32_t), sizeof(chunk_offset));
    // Get the csize of the nblock
    if (nblock < 0 || nblock >= context->nblocks) {
      BLOSC_TRACE_ERROR("Invalid block index in lazy trailer.");
      return BLOSC2_ERROR_INVALID_HEADER;
    }
    int32_t *block_csizes = (int32_t *)(src + trailer_offset + sizeof(int32_t) + sizeof(int64_t));
    int32_t block_csize = block_csizes[nblock];
    int32_t max_lazy_block_csize = context->blocksize + context->typesize * (signed)sizeof(int32_t);
    if (block_csize <= 0 || block_csize > max_lazy_block_csize) {
      BLOSC_TRACE_ERROR("Invalid lazy block size in trailer.");
      return BLOSC2_ERROR_INVALID_HEADER;
    }
    if (vlblocks && block_csize <= (int32_t)sizeof(int32_t)) {
      BLOSC_TRACE_ERROR("Lazy VL block compressed size is too small.");
      return BLOSC2_ERROR_INVALID_HEADER;
    }
    // Read the lazy block on disk
    void* fp = NULL;
    blosc2_io_cb *io_cb = blosc2_get_io_cb(context->schunk->storage->io->id);
    if (io_cb == NULL) {
      BLOSC_TRACE_ERROR("Error getting the input/output API");
      return BLOSC2_ERROR_PLUGIN_IO;
    }

    int64_t io_pos = 0;
    if (frame->sframe) {
      // The chunk is not in the frame
      fp = sframe_open_chunk(frame->urlpath, nchunk, "rb", context->schunk->storage->io);
      BLOSC_ERROR_NULL(fp, BLOSC2_ERROR_FILE_OPEN);
      // The offset of the block is src_offset
      if (src_offset < 0) {
        frame_reader_release(frame, io_cb, fp);
        BLOSC_TRACE_ERROR("Lazy block offset cannot be negative.");
        return BLOSC2_ERROR_INVALID_HEADER;
      }
      io_pos = src_offset;
    }
    else {
      fp = frame_reader_acquire(frame, context->schunk->storage->io);
      BLOSC_ERROR_NULL(fp, BLOSC2_ERROR_FILE_OPEN);
      // The offset of the block is src_offset
      if (src_offset < 0) {
        frame_reader_release(frame, io_cb, fp);
        BLOSC_TRACE_ERROR("Lazy block offset cannot be negative.");
        return BLOSC2_ERROR_INVALID_HEADER;
      }
      if (chunk_offset < 0) {
        frame_reader_release(frame, io_cb, fp);
        BLOSC_TRACE_ERROR("Lazy chunk offset cannot be negative.");
        return BLOSC2_ERROR_INVALID_HEADER;
      }
      if (frame->file_offset > INT64_MAX - chunk_offset) {
        frame_reader_release(frame, io_cb, fp);
        BLOSC_TRACE_ERROR("Lazy chunk offset overflows file position.");
        return BLOSC2_ERROR_INVALID_HEADER;
      }
      io_pos = frame->file_offset + chunk_offset;
      if (io_pos > INT64_MAX - src_offset) {
        frame_reader_release(frame, io_cb, fp);
        BLOSC_TRACE_ERROR("Lazy block offset overflows file position.");
        return BLOSC2_ERROR_INVALID_HEADER;
      }
      io_pos += src_offset;
    }
    // We can make use of tmp3 because it will be used after src is not needed anymore
    int64_t rbytes = io_cb->read((void**)&tmp3, 1, block_csize, io_pos, fp);
    frame_reader_release(frame, io_cb, fp);
    if ((int32_t)rbytes != block_csize) {
      BLOSC_TRACE_ERROR("Cannot read the (lazy) block out of the fileframe.");
      return BLOSC2_ERROR_READ_BUFFER;
    }
    src = tmp3;
    src_offset = 0;
    srcsize = block_csize;
  }

  // If the chunk is memcpyed, we just have to copy the block to dest and return
  if (memcpyed) {
    int bsize_ = leftoverblock ? chunk_nbytes % context->blocksize : bsize;
    if (!context->special_type) {
      if (chunk_nbytes + context->header_overhead != chunk_cbytes) {
        return BLOSC2_ERROR_WRITE_BUFFER;
      }
      if (chunk_cbytes < context->header_overhead + (nblock * context->blocksize) + bsize_) {
        /* Not enough input to copy block */
        return BLOSC2_ERROR_READ_BUFFER;
      }
    }
    if (!is_lazy) {
      src += context->header_overhead + nblock * context->blocksize;
    }
    _dest = dest + dest_offset;
    if (context->postfilter != NULL) {
      // We are making use of a postfilter, so use a temp for destination
      _dest = tmp;
    }
    rc = 0;
    switch (context->special_type) {
      case BLOSC2_SPECIAL_VALUE:
        // All repeated values
        rc = set_values(typesize, context->src, _dest, bsize_);
        if (rc < 0) {
          BLOSC_TRACE_ERROR("set_values failed");
          return BLOSC2_ERROR_DATA;
        }
        break;
      case BLOSC2_SPECIAL_NAN:
        rc = set_nans(context->typesize, _dest, bsize_);
        if (rc < 0) {
          BLOSC_TRACE_ERROR("set_nans failed");
          return BLOSC2_ERROR_DATA;
        }
        break;
      case BLOSC2_SPECIAL_ZERO:
        memset(_dest, 0, bsize_);
        break;
      case BLOSC2_SPECIAL_UNINIT:
        // We do nothing here
        break;
      default:
        memcpy(_dest, src, bsize_);
    }
    if (context->postfilter != NULL) {
      // Create new postfilter parameters for this block (must be private for each thread)
      blosc2_postfilter_params postparams;
      memcpy(&postparams, context->postparams, sizeof(postparams));
      postparams.input = tmp;
      postparams.output = dest + dest_offset;
      postparams.size = bsize;
      postparams.typesize = typesize;
      postparams.offset = nblock * context->blocksize;
      postparams.nchunk = context->schunk != NULL ? context->schunk->current_nchunk : -1;
      postparams.nblock = nblock;
      postparams.tid = thread_context->tid;
      postparams.ttmp = thread_context->tmp;
      postparams.ttmp_nbytes = thread_context->tmp_nbytes;
      postparams.ctx = context;

      // Execute the postfilter (the processed block will be copied to dest)
      if (context->postfilter(&postparams) != 0) {
        BLOSC_TRACE_ERROR("Execution of postfilter function failed");
        return BLOSC2_ERROR_POSTFILTER;
      }
    }
    thread_context->zfp_cell_nitems = 0;

    return bsize_;
  }

  if (!is_lazy && (src_offset <= 0 || src_offset >= srcsize)) {
    /* Invalid block src offset encountered */
    return BLOSC2_ERROR_DATA;
  }

  src += src_offset;
  if (vlblocks) {
    if (context->blockcbytes == NULL || nblock >= context->nblocks ||
        context->blockcbytes[nblock] <= (int32_t)sizeof(int32_t) ||
        src_offset > srcsize - context->blockcbytes[nblock]) {
      return BLOSC2_ERROR_DATA;
    }
    srcsize = context->blockcbytes[nblock];
  }
  else {
    srcsize -= src_offset;
  }

  if (chained_chunk) {
    /* Rebind src/srcsize to the block's inner bytes: the block span (the outer
       codec's output) is decoded into tmp2, and the stream loop below runs over
       those inner bytes unchanged. */
    int32_t bspan;
    if (vlblocks || is_lazy) {
      bspan = srcsize;
    }
    else {
      if (context->bspans == NULL || nblock >= context->nblocks) {
        return BLOSC2_ERROR_DATA;
      }
      bspan = context->bspans[nblock];
    }
    if (bspan <= 0) {
      return BLOSC2_ERROR_DATA;
    }
    int32_t inner_cap = scratch_ebsize(context, bsize);
    int32_t inner_nbytes = blosc2_chain_decode(context, src, bspan, tmp2, inner_cap, nblock);
    if (inner_nbytes < 0) {
      return inner_nbytes;
    }
    if (inner_nbytes == 0 || inner_nbytes > inner_cap) {
      /* The outer codec cannot produce the inner block in the room given; never fall
         back to treating its output as inner bytes (it would leak the plaintext). */
      return BLOSC2_ERROR_CODEC_EXPANSION;
    }
    src = tmp2;
    srcsize = inner_nbytes;
  }

  int last_filter_index = last_filter(filters, 'd');
  if (instr_codec) {
    // If instrumented, we don't want to run the filters
    _dest = dest + dest_offset;
  }
  else if (((last_filter_index >= 0) &&
       (next_filter(filters, BLOSC2_MAX_FILTERS, 'd') != BLOSC_DELTA)) ||
    context->postfilter != NULL) {
    // We are making use of some filter, so use a temp for destination
    _dest = tmp;
  }
  else {
    // If no filters, or only DELTA in pipeline
    _dest = dest + dest_offset;
  }

  /* The number of compressed data streams for this block */
  if (vlblocks) {
    nstreams = 1;
  }
  else if (!dont_split && !leftoverblock) {
    nstreams = context->typesize;
  }
  else {
    nstreams = 1;
  }

  neblock = bsize / nstreams;
  if (neblock == 0) {
    /* Not enough space to output bytes */
    BLOSC_ERROR(BLOSC2_ERROR_WRITE_BUFFER);
  }
  for (int j = 0; j < nstreams; j++) {
    if (vlblocks) {
      if (srcsize < (signed)sizeof(int32_t)) {
        /* Not enough input to read compressed bytes */
        return BLOSC2_ERROR_READ_BUFFER;
      }
      neblock = sw32_(src);
      if (neblock != bsize) {
        return BLOSC2_ERROR_DATA;
      }
      src += sizeof(int32_t);
      cbytes = srcsize - (int32_t)sizeof(int32_t);
      srcsize = 0;
    }
    else {
      if (srcsize < (signed)sizeof(int32_t)) {
        /* Not enough input to read compressed size */
        return BLOSC2_ERROR_READ_BUFFER;
      }
      srcsize -= sizeof(int32_t);
      cbytes = sw32_(src);      /* amount of compressed bytes */
      if (cbytes > 0) {
        if (srcsize < cbytes) {
          /* Not enough input to read compressed bytes */
          return BLOSC2_ERROR_READ_BUFFER;
        }
        srcsize -= cbytes;
      }
      src += sizeof(int32_t);
    }
    // ctbytes += (signed)sizeof(int32_t);

    /* Uncompress */
    if (!vlblocks && cbytes == 0) {
      // A run of 0's
      memset(_dest, 0, (unsigned int)neblock);
      nbytes = neblock;
    }
    else if (!vlblocks && cbytes < 0) {
      // A negative number means some encoding depending on the token that comes next
      uint8_t token;

      if (srcsize < (signed)sizeof(uint8_t)) {
        // Not enough input to read token */
        return BLOSC2_ERROR_READ_BUFFER;
      }
      srcsize -= sizeof(uint8_t);

      token = src[0];
      src += 1;
      // ctbytes += 1;

      // Only the run-length token (bit 0) is defined; reserved bits must be 0
      if (token == 0x1) {
        // A run of bytes that are different than 0
        if (cbytes < -255) {
          // Runs can only encode a byte
          return BLOSC2_ERROR_RUN_LENGTH;
        }
        uint8_t value = -cbytes;
        memset(_dest, value, (unsigned int)neblock);
      } else {
        BLOSC_TRACE_ERROR("Invalid or unsupported compressed stream token value - %d", token);
        return BLOSC2_ERROR_RUN_LENGTH;
      }
      nbytes = neblock;
      cbytes = 0;  // everything is encoded in the cbytes token
    }
    else if (cbytes == neblock) {
      /* A stream whose size equals its uncompressed size is the raw-copy encoding (see README_CHUNK_FORMAT.rst). */
      memcpy(_dest, src, (unsigned int)neblock);
      nbytes = (int32_t)neblock;
    }
    else {
      if (compformat == BLOSC_BLOSCLZ_FORMAT) {
        nbytes = blosclz_decompress(src, cbytes, _dest, (int)neblock);
      }
      else if (compformat == BLOSC_LZ4_FORMAT) {
        nbytes = lz4_wrap_decompress((char*)src, (size_t)cbytes,
                                     (char*)_dest, (size_t)neblock,
                                     thread_context);
      }
  #if defined(HAVE_ZLIB)
      else if (compformat == BLOSC_ZLIB_FORMAT) {
        nbytes = zlib_wrap_decompress((char*)src, (size_t)cbytes,
                                      (char*)_dest, (size_t)neblock);
      }
  #endif /*  HAVE_ZLIB */
  #if defined(HAVE_ZSTD)
      else if (compformat == BLOSC_ZSTD_FORMAT) {
        nbytes = zstd_wrap_decompress(thread_context,
                                      (char*)src, (size_t)cbytes,
                                      (char*)_dest, (size_t)neblock);
      }
  #endif /*  HAVE_ZSTD */
      else if (compformat == BLOSC_UDCODEC_FORMAT) {
        bool getcell = false;

#if defined(HAVE_ZFP)
        if ((context->compcode == BLOSC_CODEC_ZFP_FIXED_RATE) &&
            (thread_context->zfp_cell_nitems > 0)) {
          nbytes = zfp_getcell(thread_context, src, cbytes, _dest, neblock);
          if (nbytes < 0) {
            return BLOSC2_ERROR_DATA;
          }
          if (nbytes == thread_context->zfp_cell_nitems * typesize) {
            getcell = true;
          }
        }
#endif /* HAVE_ZFP */
        if (!getcell) {
          thread_context->zfp_cell_nitems = 0;
          for (int i = 0; i < g_ncodecs; ++i) {
            if (g_codecs[i].compcode == context->compcode) {
              if (g_codecs[i].decoder == NULL && g_codecs[i].decoder2 == NULL) {
                // Dynamically load codec plugin
                if (fill_codec(&g_codecs[i]) < 0) {
                  BLOSC_TRACE_ERROR("Could not load codec %d.", g_codecs[i].compcode);
                  return BLOSC2_ERROR_CODEC_SUPPORT;
                }
              }
              blosc2_dparams dparams;
              blosc2_ctx_get_dparams(context, &dparams);
              if (g_codecs[i].decoder2 != NULL) {
                blosc2_codec_params params;
                params.input = src;
                params.input_len = cbytes;
                params.output = _dest;
                params.output_len = neblock;
                params.meta = context->compcode_meta;
                params.cparams = NULL;
                params.dparams = &dparams;
                params.chunk = context->src;
                params.nchunk = context->schunk != NULL ? context->schunk->current_nchunk : -1;
                params.nblock = nblock;
                params.nstream = j;
                nbytes = g_codecs[i].decoder2(&params);
              }
              else {
                nbytes = g_codecs[i].decoder(src,
                                             cbytes,
                                             _dest,
                                             neblock,
                                             context->compcode_meta,
                                             &dparams,
                                             context->src);
              }
              goto urcodecsuccess;
            }
          }
          BLOSC_TRACE_ERROR("User-defined compressor codec %d not found during decompression", context->compcode);
          return BLOSC2_ERROR_CODEC_SUPPORT;
        }
      urcodecsuccess:
        ;
      }
      else {
        compname = clibcode_to_clibname(compformat);
        BLOSC_TRACE_ERROR(
                "Blosc has not been compiled with decompression "
                "support for '%s' format.  "
                "Please recompile for adding this support.", compname);
        return BLOSC2_ERROR_CODEC_SUPPORT;
      }

      /* Check that decompressed bytes number is correct */
      if ((nbytes != neblock) && (thread_context->zfp_cell_nitems == 0)) {
        return BLOSC2_ERROR_DATA;
      }

    }
    src += cbytes;
    // ctbytes += cbytes;
    _dest += nbytes;
    ntbytes += nbytes;
  } /* Closes j < nstreams */

  if (!instr_codec) {
    if (last_filter_index >= 0 || context->postfilter != NULL) {
      /* Apply regular filter pipeline */
      int errcode = pipeline_backward(thread_context, bsize, dest, dest_offset, tmp, tmp2, tmp3,
                                      last_filter_index, nblock);
      if (errcode < 0)
        return errcode;
    }
  }

  /* Return the number of uncompressed bytes */
  return (int)ntbytes;
}


/* Serial version for compression/decompression */
static int serial_blosc(struct thread_context* thread_context) {
  blosc2_context* context = thread_context->parent_context;
  bool vlblocks = (context->blosc2_flags2 & BLOSC2_VL_BLOCKS) != 0;
  int32_t j, bsize, leftoverblock;
  int32_t cbytes;
  int32_t ntbytes = context->output_bytes;
  int32_t* bstarts = context->bstarts;
  uint8_t* tmp = thread_context->tmp;
  uint8_t* tmp2 = thread_context->tmp2;
  int dict_training = context->use_dict && (context->dict_cdict == NULL);
  bool memcpyed = context->header_flags & (uint8_t)BLOSC_MEMCPYED;
  if (!context->do_compress && context->special_type) {
    // Fake a runlen as if it was a memcpyed chunk
    memcpyed = true;
  }

  for (j = 0; j < context->nblocks; j++) {
    if (context->do_compress && !memcpyed && !dict_training) {
      _sw32(bstarts + j, ntbytes);
    }
    bsize = vlblocks ? context->blocknbytes[j] : context->blocksize;
    leftoverblock = 0;
    if (!vlblocks && (j == context->nblocks - 1) && (context->leftover > 0)) {
      bsize = context->leftover;
      leftoverblock = 1;
    }
    if (context->do_compress) {
      if (memcpyed && !context->prefilter) {
        /* We want to memcpy only */
        memcpy(context->dest + context->header_overhead + j * context->blocksize,
               context->src + j * context->blocksize, (unsigned int)bsize);
        cbytes = (int32_t)bsize;
      }
      else {
        /* Regular compression */
        cbytes = blosc_c(thread_context, bsize, leftoverblock, j, ntbytes,
                         context->destsize,
                         vlblocks ? context->vlblock_sources[j] : context->src,
                         vlblocks ? 0 : j * context->blocksize,
                         context->dest + ntbytes, tmp, tmp2);
        if (cbytes == 0) {
          ntbytes = 0;              /* incompressible data */
          break;
        }
      }
    }
    else {
      /* Regular decompression */
      // If memcpyed we don't have a bstarts section (because it is not needed)
      int32_t src_offset = memcpyed ?
          context->header_overhead + j * context->blocksize : sw32_(bstarts + j);
      uint8_t *dest_block = (vlblocks && context->vlblock_dests != NULL) ? context->vlblock_dests[j] : context->dest;
      int32_t dest_offset = (vlblocks && context->vlblock_dests != NULL) ? 0 :
                            (vlblocks ? context->blockoffsets[j] : j * context->blocksize);
      cbytes = blosc_d(thread_context, bsize, leftoverblock, memcpyed,
                       context->src, context->srcsize, src_offset, j,
                       dest_block, dest_offset, tmp, tmp2);
    }

    if (cbytes < 0) {
      ntbytes = cbytes;         /* error in blosc_c or blosc_d */
      break;
    }
    ntbytes += cbytes;
  }

  return ntbytes;
}

static void t_blosc_do_job(void *ctxt);

/* initialize a thread_context that has already been allocated */
static int init_thread_context(struct thread_context* thread_context, blosc2_context* context, int32_t tid)
{
  int32_t ebsize;

  thread_context->parent_context = context;
  thread_context->owner_pool = NULL;
  thread_context->tid = tid;

  int32_t blocksize = context != NULL ? context->blocksize : 0;
  /* The scratch must also fit streams expanded by the codec's declared amount (e.g. encryption tags). */
  ebsize = scratch_ebsize(context, blocksize);
  thread_context->tmp_nbytes = (size_t)4 * ebsize;
  thread_context->tmp = my_malloc(thread_context->tmp_nbytes);
  BLOSC_ERROR_NULL(thread_context->tmp, BLOSC2_ERROR_MEMORY_ALLOC);
  thread_context->tmp2 = thread_context->tmp + ebsize;
  thread_context->tmp3 = thread_context->tmp2 + ebsize;
  thread_context->tmp4 = thread_context->tmp3 + ebsize;
  thread_context->tmp_blocksize = blocksize;
  thread_context->zfp_cell_nitems = 0;
  thread_context->zfp_cell_start = 0;
  #if defined(HAVE_ZSTD)
  thread_context->zstd_cctx = NULL;
  thread_context->zstd_dctx = NULL;
  #endif
  thread_context->lz4_cstream = NULL;
  thread_context->lz4hc_cstream = NULL;

  return 0;
}

static struct thread_context*
create_thread_context(blosc2_context* context, int32_t tid) {
  struct thread_context* thread_context;
  thread_context = (struct thread_context*)my_malloc(sizeof(struct thread_context));
  BLOSC_ERROR_NULL(thread_context, NULL);
  int rc = init_thread_context(thread_context, context, tid);
  if (rc < 0) {
    return NULL;
  }
  return thread_context;
}

/* free members of thread_context, but not thread_context itself */
static void destroy_thread_context(struct thread_context* thread_context) {
  my_free(thread_context->tmp);
#if defined(HAVE_ZSTD)
  if (thread_context->zstd_cctx != NULL) {
    ZSTD_freeCCtx(thread_context->zstd_cctx);
  }
  if (thread_context->zstd_dctx != NULL) {
    ZSTD_freeDCtx(thread_context->zstd_dctx);
  }
#endif
  if (thread_context->lz4_cstream != NULL) {
    LZ4_freeStream((LZ4_stream_t*)thread_context->lz4_cstream);
  }
  if (thread_context->lz4hc_cstream != NULL) {
    LZ4_freeStreamHC((LZ4_streamHC_t*)thread_context->lz4hc_cstream);
  }
}

void free_thread_context(struct thread_context* thread_context) {
  destroy_thread_context(thread_context);
  my_free(thread_context);
}


static int check_nthreads(blosc2_context* context, bool start_backend) {
  if (context->new_nthreads != context->nthreads && context->new_nthreads <= 0) {
    BLOSC_TRACE_ERROR("nthreads must be >= 1 and <= %d", INT16_MAX);
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  if (context->nthreads <= 0) {
    BLOSC_TRACE_ERROR("nthreads must be >= 1 and <= %d", INT16_MAX);
    return BLOSC2_ERROR_INVALID_PARAM;
  }

  /* Detect a pool that was torn down by blosc2_destroy() while this context
   * was still alive.  The epoch mismatch tells us the pool pointer is dangling;
   * clear it so the re-attach logic below creates a fresh one. */
  if (context->thread_backend == BLOSC_BACKEND_SHARED_POOL &&
      context->pool_epoch != g_destroy_count) {
    context->thread_pool = NULL;
    context->threads_started = 0;
    context->thread_backend = BLOSC_BACKEND_SERIAL;
  }

  if (context->new_nthreads != context->nthreads) {
    release_thread_backend(context);
    context->nthreads = context->new_nthreads;
  }
  if (start_backend && context->nthreads > 1 && context->threads_started == 0) {
    int rc;
    if (threads_callback) {
      rc = init_callback_threads(context);
    }
    else {
#if defined(_WIN32)
      rc = init_threadpool(context);
#else
      rc = attach_shared_pool(context);
#endif
    }
    if (rc < 0) {
      return rc;
    }
  }
  if (context->nthreads <= 1) {
    context->thread_backend = BLOSC_BACKEND_SERIAL;
  }

  return context->nthreads;
}

static int ensure_serial_context(blosc2_context* context) {
  if (context->serial_context == NULL) {
    context->serial_context = create_thread_context(context, 0);
  }
  else if (context->blocksize != context->serial_context->tmp_blocksize) {
    free_thread_context(context->serial_context);
    context->serial_context = create_thread_context(context, 0);
  }
  return context->serial_context != NULL ? 0 : BLOSC2_ERROR_THREAD_CREATE;
}

/* Do the compression or decompression of the buffer depending on the
   global params. */
static int do_job(blosc2_context* context) {
  int32_t ntbytes;

  /* Set sentinels */
  context->dref_not_init = 1;

  /* Apply thread-count changes before deciding whether this operation actually
     needs a parallel backend.  POSIX defers backend startup for serial jobs.
     Windows keeps its existing per-context thread lifecycle and starts/rebinds
     the backend eagerly. */
#if defined(_WIN32)
  int rc = check_nthreads(context, true);
#else
  int rc = check_nthreads(context, false);
#endif

  /* Run serially with one thread, with fewer than two full blocks of source
     data, or if thread configuration/backend setup fails. */
  if (context->nthreads == 1 || (context->sourcesize / context->blocksize) <= 1 || rc < 0) {
    if (ensure_serial_context(context) < 0) {
      return BLOSC2_ERROR_THREAD_CREATE;
    }
    ntbytes = serial_blosc(context->serial_context);
  }
  else {
    rc = check_nthreads(context, true);
    if (rc < 0) {
      /* Backend startup failed; run serially and retry on the next parallel job. */
      if (ensure_serial_context(context) < 0) {
        return BLOSC2_ERROR_THREAD_CREATE;
      }
      ntbytes = serial_blosc(context->serial_context);
    }
    else {
      ntbytes = parallel_blosc(context);
    }
  }

  return ntbytes;
}


static int initialize_context_compression(
        blosc2_context* context, const void* src, int32_t srcsize, void* dest,
        int32_t destsize, int clevel, uint8_t const *filters,
        uint8_t const *filters_meta, int32_t typesize, int compressor,
        int32_t blocksize, int16_t new_nthreads, int16_t nthreads,
        int32_t splitmode,
        int tuner_id, void *tuner_params,
        blosc2_schunk* schunk) {

  /* Set parameters */
  context->do_compress = 1;
  context->src = (const uint8_t*)src;
  context->srcsize = srcsize;
  context->dest = (uint8_t*)dest;
  context->output_bytes = 0;
  context->destsize = destsize;
  context->sourcesize = srcsize;
  context->typesize = typesize;
  context->filter_flags = filters_to_flags(filters);
  for (int i = 0; i < BLOSC2_MAX_FILTERS; i++) {
    context->filters[i] = filters[i];
    context->filters_meta[i] = filters_meta[i];
  }
  context->compcode = compressor;
  if (find_codec_max_expansion(compressor) > 0) {
    /* The primary-slot codec must be a compressor: expansion is declared only by
       the outer codec of a chain (compcode2). */
    BLOSC_TRACE_ERROR("Codec %d declares expansion and cannot be used as the inner codec.", compressor);
    return BLOSC2_ERROR_CODEC_PARAM;
  }
  context->codec2_max_expansion = find_codec_max_expansion(context->compcode2);
  context->nthreads = nthreads;
  context->new_nthreads = new_nthreads;
  context->clevel = clevel;
  context->schunk = schunk;
  context->tuner_params = tuner_params;
  context->tuner_id = tuner_id;
  context->splitmode = splitmode;
  context->header_blocksize = (int32_t)blocksize;
  context->blosc2_flags2 = 0;
  if (context->compcode2 != 0) {
    context->blosc2_flags2 |= BLOSC2_CHAINED;
  }
  if (context->blocknbytes != NULL) {
    free(context->blocknbytes);
    context->blocknbytes = NULL;
  }
  if (context->blockoffsets != NULL) {
    free(context->blockoffsets);
    context->blockoffsets = NULL;
  }
  if (context->blockcbytes != NULL) {
    free(context->blockcbytes);
    context->blockcbytes = NULL;
  }
  if (context->bspans != NULL) {
    free(context->bspans);
    context->bspans = NULL;
  }
  context->vlblock_sources = NULL;
  context->vlblock_dests = NULL;
  /* tuner some compression parameters */
  context->blocksize = (int32_t)blocksize;
  int rc = 0;
  if (context->tuner_params != NULL) {
    if (context->tuner_id < BLOSC_LAST_TUNER && context->tuner_id == BLOSC_STUNE) {
      if (blosc_stune_next_cparams(context) < 0) {
        BLOSC_TRACE_ERROR("Error in stune next_cparams func\n");
        return BLOSC2_ERROR_TUNER;
      }
    } else {
      for (int i = 0; i < g_ntuners; ++i) {
        if (g_tuners[i].id == context->tuner_id) {
          if (g_tuners[i].next_cparams == NULL) {
            if (fill_tuner(&g_tuners[i]) < 0) {
              BLOSC_TRACE_ERROR("Could not load tuner %d.", g_tuners[i].id);
              return BLOSC2_ERROR_FAILURE;
            }
          }
          if (g_tuners[i].next_cparams(context) < 0) {
            BLOSC_TRACE_ERROR("Error in tuner %d next_cparams func\n", context->tuner_id);
            return BLOSC2_ERROR_TUNER;
          }
          if (g_tuners[i].id == BLOSC_BTUNE && context->blocksize == 0) {
            // Call stune for initializing blocksize
            if (blosc_stune_next_blocksize(context) < 0) {
              BLOSC_TRACE_ERROR("Error in stune next_blocksize func\n");
              return BLOSC2_ERROR_TUNER;
            }
          }
          goto urtunersuccess;
        }
      }
      BLOSC_TRACE_ERROR("User-defined tuner %d not found\n", context->tuner_id);
      return BLOSC2_ERROR_INVALID_PARAM;
    }
  } else {
    if (context->tuner_id < BLOSC_LAST_TUNER && context->tuner_id == BLOSC_STUNE) {
      rc = blosc_stune_next_blocksize(context);
    } else {
      for (int i = 0; i < g_ntuners; ++i) {
        if (g_tuners[i].id == context->tuner_id) {
          if (g_tuners[i].next_blocksize == NULL) {
            if (fill_tuner(&g_tuners[i]) < 0) {
              BLOSC_TRACE_ERROR("Could not load tuner %d.", g_tuners[i].id);
              return BLOSC2_ERROR_FAILURE;
            }
          }
          rc = g_tuners[i].next_blocksize(context);
          goto urtunersuccess;
        }
      }
      BLOSC_TRACE_ERROR("User-defined tuner %d not found\n", context->tuner_id);
      return BLOSC2_ERROR_INVALID_PARAM;
    }
  }
  urtunersuccess:;
  if (rc < 0) {
    BLOSC_TRACE_ERROR("Error in tuner next_blocksize func\n");
    return BLOSC2_ERROR_TUNER;
  }


  /* Check buffer size limits */
  if (srcsize > BLOSC2_MAX_BUFFERSIZE) {
    BLOSC_TRACE_ERROR("Input buffer size cannot exceed %d bytes.",
                      BLOSC2_MAX_BUFFERSIZE);
    return BLOSC2_ERROR_MAX_BUFSIZE_EXCEEDED;
  }

  if (destsize < BLOSC2_MAX_OVERHEAD) {
    BLOSC_TRACE_ERROR("Output buffer size should be larger than %d bytes.",
                      BLOSC2_MAX_OVERHEAD);
    return BLOSC2_ERROR_MAX_BUFSIZE_EXCEEDED;
  }

  /* Compression level */
  if (clevel < 0 || clevel > 9) {
    /* If clevel not in 0..9, print an error */
    BLOSC_TRACE_ERROR("`clevel` parameter must be between 0 and 9!.");
    return BLOSC2_ERROR_CODEC_PARAM;
  }

  /* Dictionary support is only available for ZSTD, LZ4, and LZ4HC.
   * Skip the check when src is NULL (special-value chunks): no compression
   * will actually happen, so codec compatibility is irrelevant. */
  if (src != NULL && context->use_dict && context->compcode != BLOSC_ZSTD &&
      context->compcode != BLOSC_LZ4 && context->compcode != BLOSC_LZ4HC) {
    BLOSC_TRACE_ERROR("`use_dict` is only supported for ZSTD, LZ4, and LZ4HC codecs.");
    return BLOSC2_ERROR_CODEC_PARAM;
  }

  /* Check typesize limits */
  if (context->typesize > BLOSC2_MAXTYPESIZE) {
    // If typesize is too large for Blosc2, return an error
    BLOSC_TRACE_ERROR("Typesize cannot exceed %d bytes.", BLOSC2_MAXTYPESIZE);
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  /* Now, cap typesize so that blosc2 split machinery can continue to work */
  if (context->typesize > BLOSC_MAX_TYPESIZE) {
    /* If typesize is too large, treat buffer as an 1-byte stream. */
    context->typesize = 1;
  }

  blosc2_calculate_blocks(context);

  return 1;
}

static void release_context_dict_buffer(blosc2_context* context) {
  if (context->dict_buffer_owned && context->dict_buffer != NULL) {
    free(context->dict_buffer);
  }
  context->dict_buffer = NULL;
  context->dict_buffer_owned = false;
  context->dict_size = 0;
}


static void clear_context_decompression_dict(blosc2_context* context) {
  context->use_dict = 0;
  release_context_dict_buffer(context);
#if defined(HAVE_ZSTD)
  if (context->dict_ddict != NULL) {
    ZSTD_freeDDict(context->dict_ddict);
    context->dict_ddict = NULL;
  }
#else
  context->dict_ddict = NULL;
#endif
}


static int read_lazy_chunk_bytes(blosc2_context* context, int32_t offset, uint8_t* buffer, int32_t nbytes,
                                 const char* open_error, const char* read_error) {
  if (context->schunk == NULL || context->schunk->frame == NULL) {
    BLOSC_TRACE_ERROR("Lazy chunk needs an associated super-chunk with a frame.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }

  blosc2_frame_s* frame = (blosc2_frame_s*)context->schunk->frame;
  blosc2_io_cb* io_cb = blosc2_get_io_cb(context->schunk->storage->io->id);
  if (io_cb == NULL) {
    BLOSC_TRACE_ERROR("Error getting the input/output API");
    return BLOSC2_ERROR_PLUGIN_IO;
  }

  int32_t trailer_offset = BLOSC_EXTENDED_HEADER_LENGTH +
                           context->nblocks * (int32_t)sizeof(int32_t);
  int32_t nchunk_lazy;
  int64_t chunk_offset;
  memcpy(&nchunk_lazy, context->src + trailer_offset, sizeof(nchunk_lazy));
  memcpy(&chunk_offset, context->src + trailer_offset + (int32_t)sizeof(int32_t), sizeof(chunk_offset));

  void* fp = NULL;
  int64_t io_pos;
  if (frame->sframe) {
    fp = sframe_open_chunk(frame->urlpath, nchunk_lazy, "rb", context->schunk->storage->io);
    io_pos = offset;
  }
  else {
    if (chunk_offset < 0 || offset < 0) {
      BLOSC_TRACE_ERROR("Lazy chunk offset cannot be negative.");
      return BLOSC2_ERROR_INVALID_HEADER;
    }
    fp = frame_reader_acquire(frame, context->schunk->storage->io);
    if (frame->file_offset > INT64_MAX - chunk_offset) {
      BLOSC_TRACE_ERROR("Lazy chunk offset overflows file position.");
      if (fp != NULL) {
        frame_reader_release(frame, io_cb, fp);
      }
      return BLOSC2_ERROR_INVALID_HEADER;
    }
    io_pos = frame->file_offset + chunk_offset;
    if (io_pos > INT64_MAX - offset) {
      BLOSC_TRACE_ERROR("Lazy block offset overflows file position.");
      if (fp != NULL) {
        frame_reader_release(frame, io_cb, fp);
      }
      return BLOSC2_ERROR_INVALID_HEADER;
    }
    io_pos += offset;
  }
  if (fp == NULL) {
    BLOSC_TRACE_ERROR("%s", open_error);
    return BLOSC2_ERROR_FILE_OPEN;
  }

  uint8_t* read_buffer = buffer;
  int64_t rbytes = io_cb->read((void**)&read_buffer, 1, nbytes, io_pos, fp);
  frame_reader_release(frame, io_cb, fp);
  if (read_buffer != buffer) {
    memcpy(buffer, read_buffer, (size_t)nbytes);
    free(read_buffer);
  }
  if (rbytes != nbytes) {
    BLOSC_TRACE_ERROR("%s", read_error);
    return BLOSC2_ERROR_FILE_READ;
  }

  return 0;
}


static int load_lazy_chunk_dict(blosc2_context* context, blosc_header* header, int32_t bstarts_end) {
  int32_t dict_offset = bstarts_end;
  if (header->cbytes < dict_offset + (int32_t)sizeof(int32_t)) {
    BLOSC_TRACE_ERROR("Lazy chunk dictionary header exceeds chunk length.");
    return BLOSC2_ERROR_INVALID_HEADER;
  }

  uint8_t dict_size_buf[sizeof(int32_t)];
  int rc = read_lazy_chunk_bytes(context, dict_offset, dict_size_buf, (int32_t)sizeof(dict_size_buf),
                                 "Cannot open frame file for lazy chunk dictionary read.",
                                 "Cannot read lazy chunk dictionary size from disk.");
  if (rc < 0) {
    return rc;
  }

  context->dict_size = sw32_(dict_size_buf);
  if (context->dict_size <= 0 || context->dict_size > BLOSC2_MAXDICTSIZE) {
    BLOSC_TRACE_ERROR("Dictionary size is smaller than minimum or larger than maximum allowed.");
    return BLOSC2_ERROR_CODEC_DICT;
  }
  if (header->cbytes < dict_offset + (int32_t)sizeof(int32_t) + context->dict_size) {
    BLOSC_TRACE_ERROR("Lazy chunk dictionary exceeds chunk length.");
    return BLOSC2_ERROR_INVALID_HEADER;
  }

  context->dict_buffer = malloc((size_t)context->dict_size);
  BLOSC_ERROR_NULL(context->dict_buffer, BLOSC2_ERROR_MEMORY_ALLOC);
  context->dict_buffer_owned = true;
  rc = read_lazy_chunk_bytes(context, dict_offset + (int32_t)sizeof(int32_t),
                             context->dict_buffer, context->dict_size,
                             "Cannot open frame file for lazy chunk dictionary read.",
                             "Cannot read lazy chunk dictionary from disk.");
  if (rc < 0) {
    release_context_dict_buffer(context);
    return rc;
  }

  context->use_dict = 1;
#if defined(HAVE_ZSTD)
  if (context->compcode == BLOSC_ZSTD_FORMAT) {
    context->dict_ddict = ZSTD_createDDict(context->dict_buffer, context->dict_size);
    if (context->dict_ddict == NULL) {
      release_context_dict_buffer(context);
      BLOSC_TRACE_ERROR("Cannot create ZSTD dictionary for lazy chunk.");
      return BLOSC2_ERROR_CODEC_DICT;
    }
  }
#endif

  return 0;
}


static int initialize_context_decompression(blosc2_context* context, blosc_header* header, const void* src,
                                            int32_t srcsize, void* dest, int32_t destsize) {
  int32_t bstarts_end;
  bool vlblocks;

  context->do_compress = 0;
  context->src = (const uint8_t*)src;
  context->srcsize = srcsize;
  context->dest = (uint8_t*)dest;
  context->destsize = destsize;
  context->output_bytes = 0;
  context->vlblock_sources = NULL;
  context->vlblock_dests = NULL;
  if (context->blocknbytes != NULL) {
    free(context->blocknbytes);
    context->blocknbytes = NULL;
  }
  if (context->blockoffsets != NULL) {
    free(context->blockoffsets);
    context->blockoffsets = NULL;
  }
  if (context->blockcbytes != NULL) {
    free(context->blockcbytes);
    context->blockcbytes = NULL;
  }
  if (context->bspans != NULL) {
    free(context->bspans);
    context->bspans = NULL;
  }

  int rc = blosc2_initialize_context_from_header(context, header);
  if (rc < 0) {
    return rc;
  }
  clear_context_decompression_dict(context);
  vlblocks = (context->blosc2_flags2 & BLOSC2_VL_BLOCKS) != 0;
  bool is_lazy = ((context->header_overhead == BLOSC_EXTENDED_HEADER_LENGTH) &&
                  (context->blosc2_flags & 0x08u));

  /* Check that we have enough space to decompress */
  if (context->sourcesize > (int32_t)context->destsize) {
    return BLOSC2_ERROR_WRITE_BUFFER;
  }

  if (context->block_maskout != NULL && context->block_maskout_nitems != context->nblocks) {
    BLOSC_TRACE_ERROR("The number of items in block_maskout (%d) must match the number"
                      " of blocks in chunk (%d).",
                      context->block_maskout_nitems, context->nblocks);
    return BLOSC2_ERROR_DATA;
  }

  context->special_type = (header->blosc2_flags >> 4) & BLOSC2_SPECIAL_MASK;
  if (context->special_type > BLOSC2_SPECIAL_LASTID) {
    BLOSC_TRACE_ERROR("Unknown special values ID (%d) ",
                      context->special_type);
    return BLOSC2_ERROR_DATA;
  }

  int memcpyed = (context->header_flags & (uint8_t) BLOSC_MEMCPYED);
  if (memcpyed && (header->cbytes != header->nbytes + context->header_overhead)) {
    BLOSC_TRACE_ERROR("Wrong header info for this memcpyed chunk");
    return BLOSC2_ERROR_DATA;
  }

  if ((header->nbytes == 0) && (header->cbytes == context->header_overhead) &&
      !context->special_type) {
    // A compressed buffer with only a header can only contain a zero-length buffer
    return 0;
  }

  context->bstarts = (int32_t *) (context->src + context->header_overhead);
  bstarts_end = context->header_overhead;
  if (!context->special_type && !memcpyed) {
    size_t bstarts_end_tmp;
    size_t bstarts_nbytes;
    if (context->nblocks < 0 ||
        !checked_mul_size((size_t)context->nblocks, sizeof(int32_t), &bstarts_nbytes) ||
        !checked_add_size((size_t)context->header_overhead, bstarts_nbytes, &bstarts_end_tmp) ||
        bstarts_end_tmp > (size_t)INT32_MAX) {
      BLOSC_TRACE_ERROR("Invalid bstarts size in chunk header.");
      return BLOSC2_ERROR_INVALID_HEADER;
    }
    /* If chunk is not special or a memcpyed, we do have a bstarts section */
    bstarts_end = (int32_t)bstarts_end_tmp;
  }

  if (srcsize < bstarts_end) {
    BLOSC_TRACE_ERROR("`bstarts` exceeds length of source buffer.");
    return BLOSC2_ERROR_READ_BUFFER;
  }

  if (vlblocks && is_lazy && !context->special_type && !memcpyed) {
    size_t block_csizes_nbytes;
    size_t trailer_meta_nbytes;
    size_t lazy_trailer_end;
    if (context->srcsize < 0 || context->nblocks < 0 ||
        !checked_mul_size((size_t)context->nblocks, sizeof(int32_t), &block_csizes_nbytes) ||
        !checked_add_size(sizeof(int32_t) + sizeof(int64_t), block_csizes_nbytes, &trailer_meta_nbytes) ||
        !checked_add_size((size_t)bstarts_end, trailer_meta_nbytes, &lazy_trailer_end) ||
        (size_t)context->srcsize < lazy_trailer_end) {
      BLOSC_TRACE_ERROR("Lazy trailer exceeds source buffer.");
      return BLOSC2_ERROR_READ_BUFFER;
    }
  }
  srcsize -= bstarts_end;

  /* Read optional dictionary if flag set */
  if ((context->blosc2_flags & BLOSC2_USEDICT) && !is_lazy) {
    context->use_dict = 1;
    // The dictionary section is after the bstarts block: [int32 size | raw bytes]
    if (srcsize < (signed)sizeof(int32_t)) {
      BLOSC_TRACE_ERROR("Not enough space to read size of dictionary.");
      return BLOSC2_ERROR_READ_BUFFER;
    }
    srcsize -= sizeof(int32_t);
    // Read dictionary size
    context->dict_size = sw32_(context->src + bstarts_end);
    if (context->dict_size <= 0 || context->dict_size > BLOSC2_MAXDICTSIZE) {
      BLOSC_TRACE_ERROR("Dictionary size is smaller than minimum or larger than maximum allowed.");
      return BLOSC2_ERROR_CODEC_DICT;
    }
    if (srcsize < (int32_t)context->dict_size) {
      BLOSC_TRACE_ERROR("Not enough space to read entire dictionary.");
      return BLOSC2_ERROR_READ_BUFFER;
    }
    srcsize -= context->dict_size;
    // dict_buffer points directly into the source chunk — no copy needed
    context->dict_buffer = (void*)(context->src + bstarts_end + sizeof(int32_t));
    context->dict_buffer_owned = false;
#if defined(HAVE_ZSTD)
    // context->compcode during decompression holds the format code (flags >> 5),
    // so compare against BLOSC_ZSTD_FORMAT (not BLOSC_ZSTD).
    if (context->compcode == BLOSC_ZSTD_FORMAT) {
      context->dict_ddict = ZSTD_createDDict(context->dict_buffer, context->dict_size);
      if (context->dict_ddict == NULL) {
        BLOSC_TRACE_ERROR("Cannot create ZSTD dictionary for chunk.");
        return BLOSC2_ERROR_CODEC_DICT;
      }
    }
#endif   // HAVE_ZSTD
    // For LZ4/LZ4HC: dict_buffer and dict_size are sufficient; no digested object needed.
  }
  else if ((context->blosc2_flags & BLOSC2_USEDICT) && is_lazy) {
    rc = load_lazy_chunk_dict(context, header, bstarts_end);
    if (rc < 0) {
      return rc;
    }
  }

  if (vlblocks && !context->special_type && !memcpyed) {
    context->blocknbytes = malloc((size_t)context->nblocks * sizeof(int32_t));
    BLOSC_ERROR_NULL(context->blocknbytes, BLOSC2_ERROR_MEMORY_ALLOC);
    context->blockoffsets = malloc((size_t)context->nblocks * sizeof(int32_t));
    BLOSC_ERROR_NULL(context->blockoffsets, BLOSC2_ERROR_MEMORY_ALLOC);
    context->blockcbytes = malloc((size_t)context->nblocks * sizeof(int32_t));
    BLOSC_ERROR_NULL(context->blockcbytes, BLOSC2_ERROR_MEMORY_ALLOC);

    if (is_lazy) {
      // Lazy VL: block data is on disk, so blocknbytes is unknown at this point.
      // Populate blockcbytes from bstarts differences; blocksize gets max(blockcbytes)
      // as a safe upper bound so tmp buffers are large enough for the lazy block read.
      int32_t max_csize = 0;
      for (int32_t i = 0; i < context->nblocks; ++i) {
        int32_t bstart = sw32_(context->bstarts + i);
        int32_t next_bstart = (i + 1 < context->nblocks) ?
            sw32_(context->bstarts + i + 1) : header->cbytes;
        if (bstart < bstarts_end || next_bstart <= bstart ||
            next_bstart > header->cbytes) {
          BLOSC_TRACE_ERROR("Invalid VL-block offsets in lazy chunk.");
          return BLOSC2_ERROR_INVALID_HEADER;
        }
        context->blocknbytes[i] = 0;   // unknown until block is read from disk
        context->blockoffsets[i] = 0;  // unknown
        context->blockcbytes[i] = next_bstart - bstart;
        if (context->blockcbytes[i] > max_csize) {
          max_csize = context->blockcbytes[i];
        }
      }
      context->blocksize = max_csize;
      context->leftover = 0;
    }
    else {
      int32_t max_blocksize = 0;
      int64_t total_nbytes = 0;
      int32_t prev_bstart = 0;
      for (int32_t i = 0; i < context->nblocks; ++i) {
        int32_t bstart = sw32_(context->bstarts + i);
        int32_t next_bstart = (i + 1 < context->nblocks) ?
            sw32_(context->bstarts + i + 1) : header->cbytes;
        if (bstart < bstarts_end || bstart <= prev_bstart || next_bstart <= bstart ||
            next_bstart > header->cbytes || bstart > context->srcsize - (int32_t)sizeof(int32_t)) {
          BLOSC_TRACE_ERROR("Invalid VL-block offsets in chunk.");
          return BLOSC2_ERROR_INVALID_HEADER;
        }
        context->blocknbytes[i] = sw32_(context->src + bstart);
        context->blockcbytes[i] = next_bstart - bstart;
        if (context->blocknbytes[i] <= 0) {
          BLOSC_TRACE_ERROR("Invalid VL-block uncompressed size in chunk.");
          return BLOSC2_ERROR_INVALID_HEADER;
        }
        if (total_nbytes > INT32_MAX) {
          BLOSC_TRACE_ERROR("Invalid VL-block cumulative size in chunk.");
          return BLOSC2_ERROR_INVALID_HEADER;
        }
        context->blockoffsets[i] = (int32_t)total_nbytes;
        total_nbytes += context->blocknbytes[i];
        if (total_nbytes > context->sourcesize) {
          BLOSC_TRACE_ERROR("VL-block sizes exceed chunk nbytes.");
          return BLOSC2_ERROR_INVALID_HEADER;
        }
        if (context->blocknbytes[i] > max_blocksize) {
          max_blocksize = context->blocknbytes[i];
        }
        prev_bstart = bstart;
      }
      if (total_nbytes != context->sourcesize) {
        BLOSC_TRACE_ERROR("VL-block sizes do not add up to chunk nbytes.");
        return BLOSC2_ERROR_INVALID_HEADER;
      }
      context->blocksize = max_blocksize;
      context->leftover = 0;
    }
  }

  return 0;
}

static int write_compression_header(blosc2_context* context, bool extended_header) {
  blosc_header header;
  int dont_split;
  bool vlblocks = (context->blosc2_flags2 & BLOSC2_VL_BLOCKS) != 0;

  if (context->clevel == 0) {
    /* Compression level 0 means no compression — dicts serve no purpose here */
    context->use_dict = 0;
  }

  int dict_training = context->use_dict && (context->dict_cdict == NULL);

  context->header_flags = 0;

  if (!vlblocks && context->clevel == 0) {
    /* Compression level 0 means buffer to be memcpy'ed */
    context->header_flags |= (uint8_t)BLOSC_MEMCPYED;
  }
  if (!vlblocks && context->sourcesize < BLOSC_MIN_BUFFERSIZE) {
    /* Buffer is too small.  Try memcpy'ing. */
    context->header_flags |= (uint8_t)BLOSC_MEMCPYED;
  }

  if ((context->header_flags & BLOSC_MEMCPYED) && context->compcode2 != 0) {
    /* A memcpy'ed chunk stores plaintext without ever going through the chain's outer codec; refuse. */
    return BLOSC2_ERROR_CODEC_EXPANSION;
  }

  bool memcpyed = context->header_flags & (uint8_t)BLOSC_MEMCPYED;
  if (extended_header) {
    /* Indicate that we are building an extended header */
    context->header_overhead = BLOSC_EXTENDED_HEADER_LENGTH;
    context->header_flags |= (BLOSC_DOSHUFFLE | BLOSC_DOBITSHUFFLE);
    /* Store filter pipeline info at the end of the header */
    if (dict_training || memcpyed) {
      context->bstarts = NULL;
      context->output_bytes = context->header_overhead;
    } else {
      context->bstarts = (int32_t*)(context->dest + context->header_overhead);
      context->output_bytes = context->header_overhead + (int32_t)sizeof(int32_t) * context->nblocks;
    }
  } else {
    // Regular header
    context->header_overhead = BLOSC_MIN_HEADER_LENGTH;
    if (memcpyed) {
      context->bstarts = NULL;
      context->output_bytes = context->header_overhead;
    } else {
      context->bstarts = (int32_t *) (context->dest + context->header_overhead);
      context->output_bytes = context->header_overhead + (int32_t)sizeof(int32_t) * context->nblocks;
    }
  }

  /* If the header + block starts don't fit in destsize, fall back to memcpy */
  if (!memcpyed && context->output_bytes > context->destsize) {
    if (context->compcode2 != 0) {
      /* No room for the header; a plain-copy fallback would store the plaintext. */
      return BLOSC2_ERROR_CODEC_EXPANSION;
    }
    context->header_flags |= (uint8_t)BLOSC_MEMCPYED;
    memcpyed = true;
    context->bstarts = NULL;
    context->output_bytes = context->header_overhead;
  }

  // when memcpyed bit is set, there is no point in dealing with others
  if (!memcpyed) {
    if (context->filter_flags & BLOSC_DOSHUFFLE) {
      /* Byte-shuffle is active */
      context->header_flags |= BLOSC_DOSHUFFLE;
    }

    if (context->filter_flags & BLOSC_DOBITSHUFFLE) {
      /* Bit-shuffle is active */
      context->header_flags |= BLOSC_DOBITSHUFFLE;
    }

    if (context->filter_flags & BLOSC_DODELTA) {
      /* Delta is active */
      context->header_flags |= BLOSC_DODELTA;
    }

    dont_split = vlblocks || !split_block(context, context->typesize,
                                          context->blocksize);

    /* dont_split is in bit 4 */
    context->header_flags |= dont_split << 4;
    /* codec starts at bit 5 */
    uint8_t compformat = compcode_to_compformat(context->compcode);
    context->header_flags |= compformat << 5;
  }

  // Create blosc header and store to dest
  blosc2_initialize_header_from_context(context, &header, extended_header);

  memcpy(context->dest, &header, (extended_header) ?
    BLOSC_EXTENDED_HEADER_LENGTH : BLOSC_MIN_HEADER_LENGTH);

  return 1;
}


static int blosc_compress_context(blosc2_context* context) {
  int ntbytes = 0;
  blosc_timestamp_t last, current;
  bool memcpyed = context->header_flags & (uint8_t)BLOSC_MEMCPYED;

  blosc_set_timestamp(&last);

  if (!memcpyed) {
    /* Do the actual compression */
    ntbytes = do_job(context);
    if (ntbytes < 0) {
      return ntbytes;
    }
    if (ntbytes == 0) {
      if (context->compcode2 != 0) {
        /* Compressed output did not fit and the only fallback is a plaintext copy; refuse. */
        return BLOSC2_ERROR_CODEC_EXPANSION;
      }
      // Try out with a memcpy later on (last chance for fitting src buffer in dest).
      context->header_flags |= (uint8_t)BLOSC_MEMCPYED;
      memcpyed = true;
    }
  }

  int dont_split = (context->header_flags & 0x10) >> 4;
  int nstreams = context->nblocks;
  if (!dont_split) {
    // When splitting, the number of streams is computed differently
    if (context->leftover) {
      nstreams = (context->nblocks - 1) * context->typesize + 1;
    }
    else {
      nstreams *= context->typesize;
    }
  }

  if (memcpyed) {
    if (context->sourcesize + context->header_overhead > context->destsize) {
      /* We are exceeding maximum output size */
      ntbytes = 0;
    }
    else {
      context->output_bytes = context->header_overhead;
      ntbytes = do_job(context);
      if (ntbytes < 0) {
        return ntbytes;
      }
      // Success!  update the memcpy bit in header
      context->dest[BLOSC2_CHUNK_FLAGS] = context->header_flags;
      // and clear the memcpy bit in context (for next reuse)
      context->header_flags &= ~(uint8_t)BLOSC_MEMCPYED;
    }
  }
  else {
    // Check whether we have a run for the whole chunk
    int dict_training = context->use_dict && (context->dict_cdict == NULL);
    int start_csizes = context->header_overhead + 4 * context->nblocks;
    if (!dict_training && ntbytes == (int)(start_csizes + nstreams * sizeof(int32_t))) {
      if (context->compcode2 != 0) {
        /* Whole-chunk zero runs would become a codec-free special value, bypassing the chain's outer codec; refuse. */
        return BLOSC2_ERROR_CODEC_EXPANSION;
      }
      // The streams are all zero runs (by construction).  Encode it...
      context->dest[BLOSC2_CHUNK_BLOSC2_FLAGS] |= BLOSC2_SPECIAL_ZERO << 4;
      // ...and assign the new chunk length
      ntbytes = context->header_overhead;
    }
  }

  /* Set the number of compressed bytes in header */
  _sw32(context->dest + BLOSC2_CHUNK_CBYTES, ntbytes);
  if (context->blosc2_flags & BLOSC2_INSTR_CODEC) {
    dont_split = (context->header_flags & 0x10) >> 4;
    int32_t blocksize = dont_split ? (int32_t)sizeof(blosc2_instr) : (int32_t)sizeof(blosc2_instr) * context->typesize;
    _sw32(context->dest + BLOSC2_CHUNK_NBYTES, nstreams * (int32_t)sizeof(blosc2_instr));
    _sw32(context->dest + BLOSC2_CHUNK_BLOCKSIZE, blocksize);
  }

  /* Set the number of bytes in dest buffer (might be useful for tuner) */
  context->destsize = ntbytes;

  if (context->tuner_params != NULL) {
    blosc_set_timestamp(&current);
    double ctime = blosc_elapsed_secs(last, current);
    int rc;
    if (context->tuner_id < BLOSC_LAST_TUNER && context->tuner_id == BLOSC_STUNE) {
      rc = blosc_stune_update(context, ctime);
    } else {
      for (int i = 0; i < g_ntuners; ++i) {
        if (g_tuners[i].id == context->tuner_id) {
          if (g_tuners[i].update == NULL) {
            if (fill_tuner(&g_tuners[i]) < 0) {
              BLOSC_TRACE_ERROR("Could not load tuner %d.", g_tuners[i].id);
              return BLOSC2_ERROR_FAILURE;
            }
          }
          rc = g_tuners[i].update(context, ctime);
          goto urtunersuccess;
        }
      }
      BLOSC_TRACE_ERROR("User-defined tuner %d not found\n", context->tuner_id);
      return BLOSC2_ERROR_INVALID_PARAM;
      urtunersuccess:;
    }
    if (rc < 0) {
      BLOSC_TRACE_ERROR("Error in tuner update func\n");
      return BLOSC2_ERROR_TUNER;
    }
  }

  return ntbytes;
}


static int blosc_compress_context_without_dict(blosc2_context* context) {
  int saved_use_dict = context->use_dict;
  context->use_dict = 0;
  context->dest[BLOSC2_CHUNK_BLOSC2_FLAGS] &= ~(uint8_t)BLOSC2_USEDICT;
  int cbytes = blosc_compress_context(context);
  context->use_dict = saved_use_dict;
  return cbytes;
}


/* The public secure routine for compression with context. */
int blosc2_compress_ctx(blosc2_context* context, const void* src, int32_t srcsize,
                        void* dest, int32_t destsize) {
  int error, cbytes;

  if (context->do_compress != 1) {
    BLOSC_TRACE_ERROR("Context is not meant for compression.  Giving up.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }

  error = initialize_context_compression(
          context, src, srcsize, dest, destsize,
          context->clevel, context->filters, context->filters_meta,
          context->typesize, context->compcode, context->blocksize,
          context->new_nthreads, context->nthreads, context->splitmode,
          context->tuner_id, context->tuner_params, context->schunk);
  if (error <= 0) {
    return error;
  }

  /* Write the extended header */
  error = write_compression_header(context, true);
  if (error < 0) {
    return error;
  }

  cbytes = blosc_compress_context(context);
  if (cbytes < 0) {
    return cbytes;
  }

  if (context->use_dict && context->dict_cdict == NULL) {
    /* blosc_compress_context() overwrites context->destsize with the training-pass output
     * size.  Restore it so that the real compression pass has the correct output-buffer size. */
    context->destsize = destsize;

    bool is_lz4 = (context->compcode == BLOSC_LZ4 || context->compcode == BLOSC_LZ4HC);
    if (!is_lz4 && context->compcode != BLOSC_ZSTD) {
      const char* compname;
      compname = clibcode_to_clibname(context->compcode);
      BLOSC_TRACE_ERROR("Codec %s does not support dicts.  Giving up.",
                        compname);
      return BLOSC2_ERROR_CODEC_DICT;
    }

    // Build the dictionary out of the filters outcome and compress with it.
    // For LZ4/LZ4HC the raw samples are used directly (no training algorithm).
    // For ZSTD, ZDICT_trainFromBuffer() is used.
    int32_t dict_maxsize = BLOSC2_MAXDICTSIZE;
    // Do not make the dict more than 5% larger than uncompressed buffer
    if (dict_maxsize > srcsize / 20) {
      dict_maxsize = srcsize / 20;
    }
    void* samples_buffer = context->dest + context->header_overhead;
    unsigned nblocks = (unsigned)context->nblocks;
    int dont_split = (context->header_flags & 0x10) >> 4;
    if (!dont_split) {
      nblocks = nblocks * context->typesize;
    }
    if (nblocks < 8) {
      nblocks = 8;
    }

    unsigned sample_fraction = 16;
    size_t sample_size = context->sourcesize / nblocks / sample_fraction;

    // When the data is too small to produce useful dict samples,
    // fall back to plain compression without a dict.
    if (dict_maxsize < BLOSC2_MINUSEFULDICT || sample_size == 0) {
      BLOSC_TRACE_WARNING("Data too small for dict training (dict_maxsize=%d, sample_size=%zu)."
                          "  Falling back to plain compression.", dict_maxsize, sample_size);
      context->bstarts = (int32_t*)(context->dest + context->header_overhead);
      context->output_bytes = context->header_overhead + (int32_t)sizeof(int32_t) * context->nblocks;
      cbytes = blosc_compress_context_without_dict(context);
    }
    else if (is_lz4) {
      // LZ4/LZ4HC: use raw sample data directly as the dictionary (no training step).
      int32_t dict_actual_size = (int32_t)(nblocks * sample_size);
      if (dict_actual_size > dict_maxsize) {
        dict_actual_size = dict_maxsize;
      }

      // Reset bstarts and embed dict in the output buffer.
      context->bstarts = (int32_t*)(context->dest + context->header_overhead);
      context->output_bytes = context->header_overhead + (int32_t)sizeof(int32_t) * context->nblocks;
      /* Write dict size */
      _sw32(context->dest + context->output_bytes, dict_actual_size);
      context->output_bytes += (int32_t)sizeof(int32_t);
      /* Copy dict bytes */
      context->dict_buffer = context->dest + context->output_bytes;
      memcpy(context->dict_buffer, samples_buffer, (size_t)dict_actual_size);
      /* Build the stream used as cdict (pre-loaded with the dict bytes) */
      if (context->compcode == BLOSC_LZ4HC) {
        LZ4_streamHC_t* lz4hc_cdict = LZ4_createStreamHC();
        LZ4_loadDictHC(lz4hc_cdict, (const char*)context->dict_buffer, dict_actual_size);
        context->dict_cdict = lz4hc_cdict;
      } else {
        LZ4_stream_t* lz4_cdict = LZ4_createStream();
        LZ4_loadDict(lz4_cdict, (const char*)context->dict_buffer, dict_actual_size);
        context->dict_cdict = lz4_cdict;
      }
      context->output_bytes += dict_actual_size;
      context->dict_size = dict_actual_size;

      /* Compress with dict */
      cbytes = blosc_compress_context(context);

      // Invalidate the dictionary so the context can be reused for the next chunk
      context->dict_buffer = NULL;
      if (context->compcode == BLOSC_LZ4HC) {
        LZ4_freeStreamHC((LZ4_streamHC_t*)context->dict_cdict);
      } else {
        LZ4_freeStream((LZ4_stream_t*)context->dict_cdict);
      }
      context->dict_cdict = NULL;
    }
#ifdef HAVE_ZSTD
    else {
    // Populate the samples sizes for training the dictionary
    size_t* samples_sizes = malloc(nblocks * sizeof(size_t));
    BLOSC_ERROR_NULL(samples_sizes, BLOSC2_ERROR_MEMORY_ALLOC);
    for (size_t i = 0; i < nblocks; i++) {
      samples_sizes[i] = sample_size;
    }

    // Train from samples
    void* dict_buffer = malloc(dict_maxsize);
    if (dict_buffer == NULL) {
      free(samples_sizes);
      BLOSC_ERROR_NULL(dict_buffer, BLOSC2_ERROR_MEMORY_ALLOC);
    }
    int32_t dict_actual_size = (int32_t)ZDICT_trainFromBuffer(
        dict_buffer, dict_maxsize,
        samples_buffer, samples_sizes, nblocks);

    // TODO: experiment with parameters of low-level fast cover algorithm
    // Note that this API is still unstable.  See: https://github.com/facebook/zstd/issues/1599
    // ZDICT_fastCover_params_t fast_cover_params;
    // memset(&fast_cover_params, 0, sizeof(fast_cover_params));
    // fast_cover_params.d = nblocks;
    // fast_cover_params.steps = 4;
    // fast_cover_params.zParams.compressionLevel = context->clevel;
    // size_t dict_actual_size = ZDICT_optimizeTrainFromBuffer_fastCover(
    //   dict_buffer, dict_maxsize, samples_buffer, samples_sizes, nblocks,
    //   &fast_cover_params);

    free(samples_sizes);
    if (ZDICT_isError(dict_actual_size) != ZSTD_error_no_error) {
      BLOSC_TRACE_WARNING("ZDICT_trainFromBuffer() failed: '%s'."
                          "  Falling back to plain compression.",
                          ZDICT_getErrorName(dict_actual_size));
      free(dict_buffer);
      context->bstarts = (int32_t*)(context->dest + context->header_overhead);
      context->output_bytes = context->header_overhead + (int32_t)sizeof(int32_t) * context->nblocks;
      cbytes = blosc_compress_context_without_dict(context);
    }
    else {
    assert(dict_actual_size > 0);

    // Update bytes counter and pointers to bstarts for the new compressed buffer
    context->bstarts = (int32_t*)(context->dest + context->header_overhead);
    context->output_bytes = context->header_overhead + (int32_t)sizeof(int32_t) * context->nblocks;
    /* Write the size of trained dict at the end of bstarts */
    _sw32(context->dest + context->output_bytes, (int32_t)dict_actual_size);
    context->output_bytes += sizeof(int32_t);
    /* Write the trained dict afterwards */
    context->dict_buffer = context->dest + context->output_bytes;
    memcpy(context->dict_buffer, dict_buffer, (unsigned int)dict_actual_size);
    context->dict_cdict = ZSTD_createCDict(dict_buffer, dict_actual_size, 1);  // TODO: use get_accel()
    free(dict_buffer);      // the dictionary is copied in the header now
    context->output_bytes += (int32_t)dict_actual_size;
    context->dict_size = dict_actual_size;

    /* Compress with dict */
    cbytes = blosc_compress_context(context);

    // Invalidate the dictionary for compressing other chunks using the same context
    context->dict_buffer = NULL;
    ZSTD_freeCDict(context->dict_cdict);
    context->dict_cdict = NULL;
    }  // ZDICT_isError
    }  // ZSTD else branch
#endif  // HAVE_ZSTD
  }

  return cbytes;
}

/* Helper for reorder_vl_blocks_output: sort (bstart, logical_index) pairs by bstart */
typedef struct { int32_t bstart; int32_t idx; } vl_bstart_entry_t;
static int cmp_vl_bstart(const void *a, const void *b) {
  int32_t ba = ((const vl_bstart_entry_t *)a)->bstart;
  int32_t bb = ((const vl_bstart_entry_t *)b)->bstart;
  return (ba > bb) - (ba < bb);
}

/* Ensure that VL-block compressed data is stored in block-index order.
 *
 * The decompressor derives each block's compressed span as
 * bstarts[i+1] - bstarts[i], which requires bstarts to be monotonically
 * increasing.  Multi-threaded compression writes blocks in finish order
 * (non-deterministic), so bstarts may be out of order.  This function
 * rearranges the compressed block data in the output buffer and fixes
 * bstarts so that block 0 comes first, block 1 second, and so on.
 */
static int reorder_vl_blocks_output(blosc2_context *context) {
  int32_t nblocks = context->nblocks;
  if (nblocks <= 1) {
    return 0;
  }

  int32_t output_bytes = context->output_bytes;
  int32_t *bstarts = context->bstarts;
  uint8_t *dest = context->dest;

  /* Fast path: blocks are already in index order (serial or lucky MT) */
  bool ordered = true;
  for (int32_t i = 1; i < nblocks; i++) {
    if (sw32_(bstarts + i) < sw32_(bstarts + i - 1)) {
      ordered = false;
      break;
    }
  }
  if (ordered) {
    return 0;
  }

  /* When a dict is embedded, block data starts after [bstarts | dict_size | dict_data].
   * Use the minimum bstart to locate the actual start of the compressed block region;
   * this avoids touching (and corrupting) the dict bytes. */
  int32_t data_start = sw32_(bstarts);
  for (int32_t i = 1; i < nblocks; i++) {
    int32_t bs = sw32_(bstarts + i);
    if (bs < data_start) {
      data_start = bs;
    }
  }

  int32_t data_size = output_bytes - data_start;
  vl_bstart_entry_t *entries = malloc((size_t)nblocks * sizeof(vl_bstart_entry_t));
  int32_t *block_cbytes = malloc((size_t)nblocks * sizeof(int32_t));
  uint8_t *temp = malloc((size_t)data_size);
  if (entries == NULL || block_cbytes == NULL || temp == NULL) {
    free(entries);
    free(block_cbytes);
    free(temp);
    return BLOSC2_ERROR_MEMORY_ALLOC;
  }

  for (int32_t i = 0; i < nblocks; i++) {
    entries[i].bstart = sw32_(bstarts + i);
    entries[i].idx = i;
  }

  /* Sort entries by physical position to compute each block's compressed size */
  qsort(entries, (size_t)nblocks, sizeof(vl_bstart_entry_t), cmp_vl_bstart);

  for (int32_t j = 0; j < nblocks; j++) {
    int32_t next = (j + 1 < nblocks) ? entries[j + 1].bstart : output_bytes;
    block_cbytes[entries[j].idx] = next - entries[j].bstart;
  }

  /* Snapshot compressed block data (not the dict) so we can safely overwrite dest */
  memcpy(temp, dest + data_start, (size_t)data_size);

  /* Write blocks to dest in logical index order and update bstarts */
  int32_t cur_pos = data_start;
  for (int32_t i = 0; i < nblocks; i++) {
    int32_t old_pos = sw32_(bstarts + i);
    _sw32(bstarts + i, cur_pos);
    memcpy(dest + cur_pos, temp + (old_pos - data_start), (size_t)block_cbytes[i]);
    cur_pos += block_cbytes[i];
  }

  free(entries);
  free(block_cbytes);
  free(temp);
  return 0;
}


int blosc2_vlchunk_get_nblocks(const void* src, int32_t srcsize, int32_t* nblocks) {
  if (src == NULL || nblocks == NULL) {
    BLOSC_TRACE_ERROR("src and nblocks must not be NULL.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  blosc_header header;
  int result = read_chunk_header((const uint8_t*)src, srcsize, true, &header);
  if (result < 0) {
    return result;
  }
  if ((header.blosc2_flags2 & BLOSC2_VL_BLOCKS) == 0) {
    BLOSC_TRACE_ERROR("Chunk does not use VL blocks.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  /* For VL-block chunks the blocksize field in the header stores nblocks. */
  *nblocks = header.blocksize;
  return 0;
}


int blosc2_vlcompress_ctx(blosc2_context* context, const void* const* srcs, const int32_t* srcsizes,
                          int32_t nblocks, void* dest, int32_t destsize) {
  int error, cbytes;
  int32_t max_blocksize = 0;
  int64_t srcsize = 0;

  if (context->do_compress != 1) {
    BLOSC_TRACE_ERROR("Context is not meant for compression.  Giving up.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  if (srcs == NULL || srcsizes == NULL || nblocks <= 0) {
    BLOSC_TRACE_ERROR("Invalid sources for VL-block compression.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }

  for (int32_t i = 0; i < nblocks; ++i) {
    if (srcs[i] == NULL || srcsizes[i] <= 0) {
      BLOSC_TRACE_ERROR("Invalid VL block at index %d.", i);
      return BLOSC2_ERROR_INVALID_PARAM;
    }
    srcsize += srcsizes[i];
    if (srcsize > BLOSC2_MAX_BUFFERSIZE) {
      BLOSC_TRACE_ERROR("Input buffer size cannot exceed %d bytes.", BLOSC2_MAX_BUFFERSIZE);
      return BLOSC2_ERROR_MAX_BUFSIZE_EXCEEDED;
    }
    if (srcsizes[i] > max_blocksize) {
      max_blocksize = srcsizes[i];
    }
  }

  error = initialize_context_compression(
          context, NULL, (int32_t)srcsize, dest, destsize,
          context->clevel, context->filters, context->filters_meta,
          context->typesize, context->compcode, max_blocksize,
          context->new_nthreads, context->nthreads, context->splitmode,
          context->tuner_id, context->tuner_params, context->schunk);
  if (error <= 0) {
    return error;
  }

  if (context->compcode2 != 0) {
    /* Chained dispatch does not combine with variable-length blocks yet. */
    return BLOSC2_ERROR_CODEC_PARAM;
  }
  context->blosc2_flags2 = BLOSC2_VL_BLOCKS;
  context->header_blocksize = nblocks;
  context->nblocks = nblocks;
  context->leftover = 0;
  context->blocksize = max_blocksize;
  context->vlblock_sources = (const uint8_t**)srcs;
  context->blocknbytes = malloc((size_t)nblocks * sizeof(int32_t));
  BLOSC_ERROR_NULL(context->blocknbytes, BLOSC2_ERROR_MEMORY_ALLOC);
  memcpy(context->blocknbytes, srcsizes, (size_t)nblocks * sizeof(int32_t));

  error = write_compression_header(context, true);
  if (error < 0) {
    return error;
  }

  cbytes = blosc_compress_context(context);
  if (cbytes < 0) {
    context->vlblock_sources = NULL;
    return cbytes;
  }

  /* blosc_compress_context() overwrites context->destsize with the training-pass output
   * size (which is tiny — just the raw sample data).  Restore it so that the real
   * compression pass below has the correct output-buffer size. */
  context->destsize = destsize;

#ifdef HAVE_ZSTD
  if (context->use_dict && context->dict_cdict == NULL) {
    bool is_lz4 = (context->compcode == BLOSC_LZ4 || context->compcode == BLOSC_LZ4HC);
    // The first blosc_compress_context() above was a dict-training pass that stored
    // raw (uncompressed) VL block data at dest+header_overhead as samples.  Now build
    // the dictionary from those samples and do the real compression pass.
    int32_t dict_maxsize = BLOSC2_MAXDICTSIZE;
    // Do not make the dict more than 5% of the uncompressed size
    if (dict_maxsize > (int32_t)srcsize / 20) {
      dict_maxsize = (int32_t)srcsize / 20;
    }
    // Mirror the sample_size guard from blosc2_compress_ctx: if the average
    // per-block sample is too small for useful dict training, fall back.
    size_t vl_sample_size = (nblocks > 0) ? ((size_t)srcsize / (size_t)nblocks / 16) : 0;
    if (dict_maxsize < BLOSC2_MINUSEFULDICT || nblocks < 8 || vl_sample_size == 0) {
      // Data is too small or too few VL blocks to build a useful dictionary;
      // fall back to plain compression without a dict.
      context->bstarts = (int32_t*)(context->dest + context->header_overhead);
      context->output_bytes = context->header_overhead + (int32_t)sizeof(int32_t) * nblocks;
      context->vlblock_sources = (const uint8_t**)srcs;
      cbytes = blosc_compress_context_without_dict(context);
      context->vlblock_sources = NULL;
    }
    else if (is_lz4) {
      // LZ4/LZ4HC: use the concatenated raw VL block data directly as the dictionary.
      void* samples_buffer = context->dest + context->header_overhead;
      int32_t total_raw = 0;
      for (int32_t i = 0; i < nblocks; i++) {
        total_raw += context->blocknbytes[i];
      }
      int32_t dict_actual_size = total_raw < dict_maxsize ? total_raw : dict_maxsize;

      context->bstarts = (int32_t*)(context->dest + context->header_overhead);
      context->output_bytes = context->header_overhead + (int32_t)sizeof(int32_t) * nblocks;
      _sw32(context->dest + context->output_bytes, dict_actual_size);
      context->output_bytes += (int32_t)sizeof(int32_t);
      context->dict_buffer = context->dest + context->output_bytes;
      memcpy(context->dict_buffer, samples_buffer, (size_t)dict_actual_size);
      if (context->compcode == BLOSC_LZ4HC) {
        LZ4_streamHC_t* lz4hc_cdict = LZ4_createStreamHC();
        LZ4_loadDictHC(lz4hc_cdict, (const char*)context->dict_buffer, dict_actual_size);
        context->dict_cdict = lz4hc_cdict;
      } else {
        LZ4_stream_t* lz4_cdict = LZ4_createStream();
        LZ4_loadDict(lz4_cdict, (const char*)context->dict_buffer, dict_actual_size);
        context->dict_cdict = lz4_cdict;
      }
      context->output_bytes += dict_actual_size;
      context->dict_size = dict_actual_size;

      context->vlblock_sources = (const uint8_t**)srcs;
      cbytes = blosc_compress_context(context);
      context->vlblock_sources = NULL;

      context->dict_buffer = NULL;
      if (context->compcode == BLOSC_LZ4HC) {
        LZ4_freeStreamHC((LZ4_streamHC_t*)context->dict_cdict);
      } else {
        LZ4_freeStream((LZ4_stream_t*)context->dict_cdict);
      }
      context->dict_cdict = NULL;
    }
    else {
      // ZSTD: use ZDICT_trainFromBuffer for dictionary training.
      // The training pass left all VL blocks concatenated at dest+header_overhead.
      // Use the actual per-block sizes as ZDICT sample sizes so that each VL block
      // is treated as a complete, independent training example.
      void* samples_buffer = context->dest + context->header_overhead;
      size_t* samples_sizes = malloc((size_t)nblocks * sizeof(size_t));
      if (samples_sizes == NULL) {
        context->vlblock_sources = NULL;
        return BLOSC2_ERROR_MEMORY_ALLOC;
      }
      for (int32_t i = 0; i < nblocks; i++) {
        samples_sizes[i] = (size_t)context->blocknbytes[i];
      }
      void* dict_buffer = malloc((size_t)dict_maxsize);
      if (dict_buffer == NULL) {
        free(samples_sizes);
        context->vlblock_sources = NULL;
        return BLOSC2_ERROR_MEMORY_ALLOC;
      }
      int32_t dict_actual_size = (int32_t)ZDICT_trainFromBuffer(
          dict_buffer, (size_t)dict_maxsize, samples_buffer, samples_sizes, (unsigned)nblocks);
      free(samples_sizes);
      if (ZDICT_isError(dict_actual_size) != ZSTD_error_no_error) {
        // Training failed (e.g. data is too small for a useful ZSTD dict).
        // Fall back to plain compression rather than returning an error.
        BLOSC_TRACE_WARNING("ZDICT_trainFromBuffer() failed ('%s'); falling back to plain compression.",
                            ZDICT_getErrorName(dict_actual_size));
        free(dict_buffer);
        context->bstarts = (int32_t*)(context->dest + context->header_overhead);
        context->output_bytes = context->header_overhead + (int32_t)sizeof(int32_t) * nblocks;
        context->vlblock_sources = (const uint8_t**)srcs;
        cbytes = blosc_compress_context_without_dict(context);
        context->vlblock_sources = NULL;
      }
      else {
        // Set up bstarts and embed the trained dictionary in the output buffer.
        // Layout after header: [bstarts | dict_size(int32) | dict_data | compressed blocks]
        context->bstarts = (int32_t*)(context->dest + context->header_overhead);
        context->output_bytes = context->header_overhead + (int32_t)sizeof(int32_t) * nblocks;
        _sw32(context->dest + context->output_bytes, dict_actual_size);
        context->output_bytes += (int32_t)sizeof(int32_t);
        context->dict_buffer = context->dest + context->output_bytes;
        memcpy(context->dict_buffer, dict_buffer, (size_t)dict_actual_size);
        context->dict_cdict = ZSTD_createCDict(dict_buffer, (size_t)dict_actual_size, 1);
        free(dict_buffer);
        context->output_bytes += dict_actual_size;
        context->dict_size = dict_actual_size;

        /* Actual compression pass using the trained dictionary */
        context->vlblock_sources = (const uint8_t**)srcs;
        cbytes = blosc_compress_context(context);
        context->vlblock_sources = NULL;

        /* Invalidate the dictionary so the context can be reused for the next chunk */
        context->dict_buffer = NULL;
        ZSTD_freeCDict(context->dict_cdict);
        context->dict_cdict = NULL;
      }
    }
    if (cbytes < 0) {
      return cbytes;
    }
  }
#else
  if (context->use_dict && context->dict_cdict == NULL) {
    bool is_lz4 = (context->compcode == BLOSC_LZ4 || context->compcode == BLOSC_LZ4HC);
    int32_t dict_maxsize = BLOSC2_MAXDICTSIZE;
    if (dict_maxsize > (int32_t)srcsize / 20) {
      dict_maxsize = (int32_t)srcsize / 20;
    }
    size_t vl_sample_size_lz4 = (nblocks > 0) ? ((size_t)srcsize / (size_t)nblocks / 16) : 0;
    if (!is_lz4 || dict_maxsize < BLOSC2_MINUSEFULDICT || nblocks < 8 || vl_sample_size_lz4 == 0) {
      context->bstarts = (int32_t*)(context->dest + context->header_overhead);
      context->output_bytes = context->header_overhead + (int32_t)sizeof(int32_t) * nblocks;
      context->vlblock_sources = (const uint8_t**)srcs;
      cbytes = blosc_compress_context_without_dict(context);
      context->vlblock_sources = NULL;
    }
    else {
      void* samples_buffer = context->dest + context->header_overhead;
      int32_t total_raw = 0;
      for (int32_t i = 0; i < nblocks; i++) {
        total_raw += context->blocknbytes[i];
      }
      int32_t dict_actual_size = total_raw < dict_maxsize ? total_raw : dict_maxsize;

      context->bstarts = (int32_t*)(context->dest + context->header_overhead);
      context->output_bytes = context->header_overhead + (int32_t)sizeof(int32_t) * nblocks;
      _sw32(context->dest + context->output_bytes, dict_actual_size);
      context->output_bytes += (int32_t)sizeof(int32_t);
      context->dict_buffer = context->dest + context->output_bytes;
      memcpy(context->dict_buffer, samples_buffer, (size_t)dict_actual_size);
      if (context->compcode == BLOSC_LZ4HC) {
        LZ4_streamHC_t* lz4hc_cdict = LZ4_createStreamHC();
        LZ4_loadDictHC(lz4hc_cdict, (const char*)context->dict_buffer, dict_actual_size);
        context->dict_cdict = lz4hc_cdict;
      } else {
        LZ4_stream_t* lz4_cdict = LZ4_createStream();
        LZ4_loadDict(lz4_cdict, (const char*)context->dict_buffer, dict_actual_size);
        context->dict_cdict = lz4_cdict;
      }
      context->output_bytes += dict_actual_size;
      context->dict_size = dict_actual_size;

      context->vlblock_sources = (const uint8_t**)srcs;
      cbytes = blosc_compress_context(context);
      context->vlblock_sources = NULL;

      context->dict_buffer = NULL;
      if (context->compcode == BLOSC_LZ4HC) {
        LZ4_freeStreamHC((LZ4_streamHC_t*)context->dict_cdict);
      } else {
        LZ4_freeStream((LZ4_stream_t*)context->dict_cdict);
      }
      context->dict_cdict = NULL;
    }
    if (cbytes < 0) {
      return cbytes;
    }
  }
#endif  // HAVE_ZSTD

  context->vlblock_sources = NULL;

  /* Multi-threaded compression may have written blocks in non-index order.
   * Rearrange the output so that bstarts is monotonically increasing, as
   * required by the decompressor. */
  error = reorder_vl_blocks_output(context);
  if (error < 0) {
    return error;
  }

  return cbytes;
}


void build_filters(const int doshuffle, const int delta,
                   const int32_t typesize, uint8_t* filters) {

  /* Fill the end part of the filter pipeline */
  if ((doshuffle == BLOSC_SHUFFLE) && (typesize > 1))
    filters[BLOSC2_MAX_FILTERS - 1] = BLOSC_SHUFFLE;
  if (doshuffle == BLOSC_BITSHUFFLE)
    filters[BLOSC2_MAX_FILTERS - 1] = BLOSC_BITSHUFFLE;
  if (doshuffle == BLOSC_NOSHUFFLE)
    filters[BLOSC2_MAX_FILTERS - 1] = BLOSC_NOSHUFFLE;
  if (delta)
    filters[BLOSC2_MAX_FILTERS - 2] = BLOSC_DELTA;
}

/* The public secure routine for compression. */
int blosc2_compress(int clevel, int doshuffle, int32_t typesize,
                    const void* src, int32_t srcsize, void* dest, int32_t destsize) {
  int error;
  int result;
  char* envvar;

  /* Check whether the library should be initialized */
  if (!g_initlib) blosc2_init();

  /* Check for a BLOSC_CLEVEL environment variable */
  envvar = getenv("BLOSC_CLEVEL");
  if (envvar != NULL) {
    long value;
    errno = 0; /* To distinguish success/failure after call */
    value = strtol(envvar, NULL, 10);
    if ((errno != EINVAL) && (value >= 0)) {
      clevel = (int)value;
    }
    else {
      BLOSC_TRACE_WARNING("BLOSC_CLEVEL environment variable '%s' not recognized\n", envvar);
    }
  }

  /* Check for a BLOSC_SHUFFLE environment variable */
  envvar = getenv("BLOSC_SHUFFLE");
  if (envvar != NULL) {
    if (strcmp(envvar, "NOSHUFFLE") == 0) {
      doshuffle = BLOSC_NOSHUFFLE;
    }
    else if (strcmp(envvar, "SHUFFLE") == 0) {
      doshuffle = BLOSC_SHUFFLE;
    }
    else if (strcmp(envvar, "BITSHUFFLE") == 0) {
      doshuffle = BLOSC_BITSHUFFLE;
    }
    else {
      BLOSC_TRACE_WARNING("BLOSC_SHUFFLE environment variable '%s' not recognized\n", envvar);
    }
  }

  /* Check for a BLOSC_DELTA environment variable */
  envvar = getenv("BLOSC_DELTA");
  if (envvar != NULL) {
    if (strcmp(envvar, "1") == 0) {
      blosc2_set_delta(1);
    } else if (strcmp(envvar, "0") == 0) {
      blosc2_set_delta(0);
    }
    else {
      BLOSC_TRACE_WARNING("BLOSC_DELTA environment variable '%s' not recognized\n", envvar);
    }
  }

  /* Check for a BLOSC_TYPESIZE environment variable */
  envvar = getenv("BLOSC_TYPESIZE");
  if (envvar != NULL) {
    long value;
    errno = 0; /* To distinguish success/failure after call */
    value = strtol(envvar, NULL, 10);
    if ((errno != EINVAL) && (value > 0)) {
      typesize = (int32_t)value;
    }
    else {
      BLOSC_TRACE_WARNING("BLOSC_TYPESIZE environment variable '%s' not recognized\n", envvar);
    }
  }

  /* Check for a BLOSC_COMPRESSOR environment variable */
  envvar = getenv("BLOSC_COMPRESSOR");
  if (envvar != NULL) {
    result = blosc1_set_compressor(envvar);
    if (result < 0) {
      BLOSC_TRACE_WARNING("BLOSC_COMPRESSOR environment variable '%s' not recognized\n", envvar);
    }
  }

  /* Check for a BLOSC_BLOCKSIZE environment variable */
  envvar = getenv("BLOSC_BLOCKSIZE");
  if (envvar != NULL) {
    long blocksize;
    errno = 0; /* To distinguish success/failure after call */
    blocksize = strtol(envvar, NULL, 10);
    if ((errno != EINVAL) && (blocksize > 0)) {
      blosc1_set_blocksize((size_t) blocksize);
    }
    else {
      BLOSC_TRACE_WARNING("BLOSC_BLOCKSIZE environment variable '%s' not recognized\n", envvar);
    }
  }

  /* Check for a BLOSC_NTHREADS environment variable */
  envvar = getenv("BLOSC_NTHREADS");
  if (envvar != NULL) {
    long nthreads;
    errno = 0; /* To distinguish success/failure after call */
    nthreads = strtol(envvar, NULL, 10);
    if ((errno != EINVAL) && (nthreads > 0)) {
      result = blosc2_set_nthreads((int16_t) nthreads);
      if (result < 0) {
        BLOSC_TRACE_WARNING("BLOSC_NTHREADS environment variable '%s' not recognized\n", envvar);
      }
    }
  }

  /* Check for a BLOSC_SPLITMODE environment variable */
  envvar = getenv("BLOSC_SPLITMODE");
  if (envvar != NULL) {
    int32_t splitmode = -1;
    if (strcmp(envvar, "ALWAYS") == 0) {
      splitmode = BLOSC_ALWAYS_SPLIT;
    }
    else if (strcmp(envvar, "NEVER") == 0) {
      splitmode = BLOSC_NEVER_SPLIT;
    }
    else if (strcmp(envvar, "AUTO") == 0) {
      splitmode = BLOSC_AUTO_SPLIT;
    }
    else if (strcmp(envvar, "FORWARD_COMPAT") == 0) {
      splitmode = BLOSC_FORWARD_COMPAT_SPLIT;
    }
    else {
      BLOSC_TRACE_WARNING("BLOSC_SPLITMODE environment variable '%s' not recognized\n", envvar);
    }

    if (splitmode >= 0) {
      blosc1_set_splitmode(splitmode);
    }
  }

  /* Check for a BLOSC_NOLOCK environment variable.  It is important
     that this should be the last env var so that it can take the
     previous ones into account */
  envvar = getenv("BLOSC_NOLOCK");
  if (envvar != NULL) {
    // TODO: here is the only place that returns an extended header from
    //  a blosc1_compress() call.  This should probably be fixed.
    const char *compname;
    blosc2_context *cctx;
    blosc2_cparams cparams = BLOSC2_CPARAMS_DEFAULTS;

    blosc2_compcode_to_compname(g_compressor, &compname);
    /* Create a context for compression */
    build_filters(doshuffle, g_delta, typesize, cparams.filters);
    // TODO: cparams can be shared in a multithreaded environment.  do a copy!
    cparams.typesize = (uint8_t)typesize;
    cparams.compcode = (uint8_t)g_compressor;
    cparams.clevel = (uint8_t)clevel;
    cparams.nthreads = g_nthreads;
    cparams.splitmode = g_splitmode;
    cctx = blosc2_create_cctx(cparams);
    if (cctx == NULL) {
      BLOSC_TRACE_ERROR("Error while creating the compression context");
      return BLOSC2_ERROR_NULL_POINTER;
    }
    /* Do the actual compression */
    result = blosc2_compress_ctx(cctx, src, srcsize, dest, destsize);
    /* Release context resources */
    blosc2_free_ctx(cctx);
    return result;
  }

  blosc2_pthread_mutex_lock(&global_comp_mutex);

  /* Initialize a context compression */
  uint8_t* filters = calloc(1, BLOSC2_MAX_FILTERS);
  BLOSC_ERROR_NULL(filters, BLOSC2_ERROR_MEMORY_ALLOC);
  uint8_t* filters_meta = calloc(1, BLOSC2_MAX_FILTERS);
  BLOSC_ERROR_NULL(filters_meta, BLOSC2_ERROR_MEMORY_ALLOC);
  build_filters(doshuffle, g_delta, typesize, filters);
  error = initialize_context_compression(
          g_global_context, src, srcsize, dest, destsize, clevel, filters,
          filters_meta, (int32_t)typesize, g_compressor, g_force_blocksize, g_nthreads, g_nthreads,
          g_splitmode, g_tuner, NULL, g_schunk);
  free(filters);
  free(filters_meta);
  if (error <= 0) {
    blosc2_pthread_mutex_unlock(&global_comp_mutex);
    return error;
  }

  envvar = getenv("BLOSC_BLOSC1_COMPAT");
  if (envvar != NULL) {
    /* Write chunk header without extended header (Blosc1 compatibility mode) */
    error = write_compression_header(g_global_context, false);
  }
  else {
    error = write_compression_header(g_global_context, true);
  }
  if (error < 0) {
    blosc2_pthread_mutex_unlock(&global_comp_mutex);
    return error;
  }

  result = blosc_compress_context(g_global_context);

  blosc2_pthread_mutex_unlock(&global_comp_mutex);

  return result;
}


/* The public routine for compression. */
int blosc1_compress(int clevel, int doshuffle, size_t typesize, size_t nbytes,
                    const void* src, void* dest, size_t destsize) {
  return blosc2_compress(clevel, doshuffle, (int32_t)typesize, src, (int32_t)nbytes, dest, (int32_t)destsize);
}



static int blosc_run_decompression_with_context(blosc2_context* context, const void* src, int32_t srcsize,
                                                void* dest, int32_t destsize) {
  blosc_header header;
  int32_t ntbytes;
  int rc;

  rc = read_chunk_header(src, srcsize, true, &header);
  if (rc < 0) {
    return rc;
  }

  if (header.nbytes > destsize) {
    // Not enough space for writing into the destination
    return BLOSC2_ERROR_WRITE_BUFFER;
  }

  rc = initialize_context_decompression(context, &header, src, srcsize, dest, destsize);
  if (rc < 0) {
    return rc;
  }

  /* Do the actual decompression */
  ntbytes = do_job(context);
  if (ntbytes < 0) {
    return ntbytes;
  }

  assert(ntbytes <= (int32_t)destsize);
  return ntbytes;
}


/* The public secure routine for decompression with context. */
int blosc2_decompress_ctx(blosc2_context* context, const void* src, int32_t srcsize,
                          void* dest, int32_t destsize) {
  int result;

  if (context->do_compress != 0) {
    BLOSC_TRACE_ERROR("Context is not meant for decompression.  Giving up.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }

  result = blosc_run_decompression_with_context(context, src, srcsize, dest, destsize);

  // Reset a possible block_maskout
  if (context->block_maskout != NULL) {
    free(context->block_maskout);
    context->block_maskout = NULL;
  }
  context->block_maskout_nitems = 0;

  return result;
}

int blosc2_vldecompress_ctx(blosc2_context* context, const void* src, int32_t srcsize,
                            void** dests, int32_t* destsizes, int32_t maxblocks) {
  int result;
  blosc_header header;

  if (context->do_compress != 0) {
    BLOSC_TRACE_ERROR("Context is not meant for decompression.  Giving up.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  if (dests == NULL || destsizes == NULL || maxblocks <= 0) {
    BLOSC_TRACE_ERROR("Invalid destinations for VL-block decompression.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }

  result = read_chunk_header(src, srcsize, true, &header);
  if (result < 0) {
    return result;
  }
  if ((header.blosc2_flags2 & BLOSC2_VL_BLOCKS) == 0) {
    BLOSC_TRACE_ERROR("Chunk does not use VL blocks.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }

  result = initialize_context_decompression(context, &header, src, srcsize, NULL, header.nbytes);
  if (result < 0) {
    return result;
  }
  if (context->nblocks > maxblocks) {
    BLOSC_TRACE_ERROR("Not enough output entries for VL-block decompression.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }

  for (int32_t i = 0; i < context->nblocks; ++i) {
    destsizes[i] = context->blocknbytes[i];
    dests[i] = malloc((size_t)destsizes[i]);
    BLOSC_ERROR_NULL(dests[i], BLOSC2_ERROR_MEMORY_ALLOC);
  }

  context->vlblock_dests = (uint8_t**)dests;
  result = do_job(context);
  context->vlblock_dests = NULL;
  if (result < 0) {
    for (int32_t i = 0; i < context->nblocks; ++i) {
      free(dests[i]);
      dests[i] = NULL;
    }
    return result;
  }

  return context->nblocks;
}


/* Decompress a single VL block from an already-initialised decompression
 * context.  The context must have been prepared by initialize_context_decompression()
 * on a VL-block chunk so that blocknbytes[], blockoffsets[], blockcbytes[], and
 * bstarts[] are all valid.
 *
 * On success, *dest points to a newly allocated buffer of *destsize bytes that
 * the caller must free().  Returns *destsize, or a negative error code. */
static int decompress_single_vlblock(blosc2_context* context, int32_t nblock,
                                     uint8_t** dest, int32_t* destsize) {
  if (nblock < 0 || nblock >= context->nblocks) {
    BLOSC_TRACE_ERROR("nblock (%d) out of range [0, %d).", nblock, context->nblocks);
    return BLOSC2_ERROR_INVALID_PARAM;
  }

  // For lazy VL chunks blocknbytes[nblock] == 0 because the uncompressed size is
  // stored as the first 4 bytes of the block span on disk, not in the in-memory
  // header.  Peek at the file to resolve it before we can allocate the output buffer.
  if (context->blocknbytes[nblock] == 0) {
    if (context->schunk == NULL || context->schunk->frame == NULL) {
      BLOSC_TRACE_ERROR("Lazy VL block needs an associated super-chunk with a frame.");
      return BLOSC2_ERROR_INVALID_PARAM;
    }
    blosc2_frame_s* frame = (blosc2_frame_s*)context->schunk->frame;
    blosc2_io_cb *io_cb = blosc2_get_io_cb(context->schunk->storage->io->id);
    if (io_cb == NULL) {
      BLOSC_TRACE_ERROR("Error getting the input/output API");
      return BLOSC2_ERROR_PLUGIN_IO;
    }

    // Lazy chunk trailer: [nchunk int32 | chunk_offset int64 | block_csizes int32*N]
    int64_t trailer_offset = (int64_t)BLOSC_EXTENDED_HEADER_LENGTH +
                             (int64_t)context->nblocks * (int64_t)sizeof(int32_t);
    int64_t trailer_min_end = trailer_offset + (int64_t)sizeof(int32_t) + (int64_t)sizeof(int64_t);
    int64_t block_csize_pos = trailer_min_end + ((int64_t)nblock * (int64_t)sizeof(int32_t));
    if (trailer_offset < 0 || block_csize_pos < 0 ||
        (block_csize_pos + (int64_t)sizeof(int32_t)) > context->srcsize) {
      BLOSC_TRACE_ERROR("Malformed lazy trailer exceeds chunk bounds.");
      return BLOSC2_ERROR_INVALID_HEADER;
    }
    int32_t nchunk_lazy;
    int64_t chunk_offset;
    memcpy(&nchunk_lazy, context->src + trailer_offset, sizeof(nchunk_lazy));
    memcpy(&chunk_offset, context->src + trailer_offset + (int32_t)sizeof(int32_t), sizeof(chunk_offset));
    int32_t block_csize = *(const int32_t*)(context->src + block_csize_pos);
    if (block_csize < (int32_t)sizeof(int32_t)) {
      BLOSC_TRACE_ERROR("Lazy VL block compressed size is too small.");
      return BLOSC2_ERROR_INVALID_HEADER;
    }
    int32_t bstart = sw32_(context->bstarts + nblock);
    if (bstart < 0) {
      BLOSC_TRACE_ERROR("Lazy VL block offset cannot be negative.");
      return BLOSC2_ERROR_INVALID_HEADER;
    }

    void* fp = NULL;
    int64_t io_pos;
    if (frame->sframe) {
      fp = sframe_open_chunk(frame->urlpath, nchunk_lazy, "rb", context->schunk->storage->io);
      io_pos = bstart;
    }
    else {
      fp = frame_reader_acquire(frame, context->schunk->storage->io);
      if (fp == NULL) {
        BLOSC_TRACE_ERROR("Cannot open frame file for lazy VL block size peek.");
        return BLOSC2_ERROR_FILE_OPEN;
      }
      if (chunk_offset < 0) {
        BLOSC_TRACE_ERROR("Lazy chunk offset cannot be negative.");
        frame_reader_release(frame, io_cb, fp);
        return BLOSC2_ERROR_INVALID_HEADER;
      }
      if (frame->file_offset > INT64_MAX - chunk_offset) {
        BLOSC_TRACE_ERROR("Lazy chunk offset overflows file position.");
        frame_reader_release(frame, io_cb, fp);
        return BLOSC2_ERROR_INVALID_HEADER;
      }
      io_pos = frame->file_offset + chunk_offset;
      if (io_pos > INT64_MAX - bstart) {
        BLOSC_TRACE_ERROR("Lazy block offset overflows file position.");
        frame_reader_release(frame, io_cb, fp);
        return BLOSC2_ERROR_INVALID_HEADER;
      }
      io_pos += bstart;
    }
    if (fp == NULL) {
      BLOSC_TRACE_ERROR("Cannot open frame file for lazy VL block size peek.");
      return BLOSC2_ERROR_FILE_OPEN;
    }

    // Read only the 4-byte uncompressed-size prefix of the block span.
    uint8_t nbuf[sizeof(int32_t)];
    uint8_t* nbufp = nbuf;
    int64_t rbytes = io_cb->read((void**)&nbufp, 1, sizeof(int32_t), io_pos, fp);
    frame_reader_release(frame, io_cb, fp);
    if (nbufp != nbuf) {
      // io_cb allocated new memory; copy the result and free.
      memcpy(nbuf, nbufp, sizeof(int32_t));
      free(nbufp);
    }
    if (rbytes != (int64_t)sizeof(int32_t)) {
      BLOSC_TRACE_ERROR("Cannot read VL-block uncompressed-size prefix from disk.");
      return BLOSC2_ERROR_FILE_READ;
    }
    int32_t neblock = sw32_(nbuf);
    if (neblock <= 0) {
      BLOSC_TRACE_ERROR("Invalid VL-block uncompressed size read from disk.");
      return BLOSC2_ERROR_INVALID_HEADER;
    }
    context->blocknbytes[nblock] = neblock;
    // Keep blocksize as an upper bound for tmp buffer allocation.
    if (neblock > context->blocksize) {
      context->blocksize = neblock;
    }
  }

  int32_t bsize = context->blocknbytes[nblock];
  uint8_t* buf = malloc((size_t)bsize);
  if (buf == NULL) {
    return BLOSC2_ERROR_MEMORY_ALLOC;
  }

  /* Ensure we have a serial thread context sized for this blocksize. */
  if (context->serial_context == NULL) {
    context->serial_context = create_thread_context(context, 0);
  }
  else if (context->blocksize != context->serial_context->tmp_blocksize) {
    free_thread_context(context->serial_context);
    context->serial_context = create_thread_context(context, 0);
  }
  if (context->serial_context == NULL) {
    free(buf);
    return BLOSC2_ERROR_THREAD_CREATE;
  }

  bool memcpyed = (context->header_flags & (uint8_t)BLOSC_MEMCPYED) != 0;
  int32_t src_offset = sw32_(context->bstarts + nblock);
  int cbytes = blosc_d(context->serial_context, bsize, 0, memcpyed,
                       context->src, context->srcsize, src_offset, nblock,
                       buf, 0,
                       context->serial_context->tmp, context->serial_context->tmp2);
  if (cbytes < 0) {
    free(buf);
    return cbytes;
  }

  *dest = buf;
  *destsize = bsize;
  return bsize;
}


int blosc2_vldecompress_block_ctx(blosc2_context* context, const void* src, int32_t srcsize,
                                  int32_t nblock, uint8_t** dest, int32_t* destsize) {
  if (context->do_compress != 0) {
    BLOSC_TRACE_ERROR("Context is not meant for decompression.  Giving up.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  if (dest == NULL || destsize == NULL) {
    BLOSC_TRACE_ERROR("dest and destsize must not be NULL.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }

  blosc_header header;
  int result = read_chunk_header((const uint8_t*)src, srcsize, true, &header);
  if (result < 0) {
    return result;
  }
  if ((header.blosc2_flags2 & BLOSC2_VL_BLOCKS) == 0) {
    BLOSC_TRACE_ERROR("Chunk does not use VL blocks.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }

  /* Pass header.nbytes as destsize so the size-check inside
   * initialize_context_decompression passes; context->dest is set to NULL and
   * is never written by blosc_d (which uses its own dest argument). */
  result = initialize_context_decompression(context, &header, src, srcsize, NULL, header.nbytes);
  if (result < 0) {
    return result;
  }

  return decompress_single_vlblock(context, nblock, dest, destsize);
}


/* The public secure routine for decompression. */
int blosc2_decompress(const void* src, int32_t srcsize, void* dest, int32_t destsize) {
  int result;
  char* envvar;
  long nthreads;
  blosc2_context *dctx;
  blosc2_dparams dparams = BLOSC2_DPARAMS_DEFAULTS;

  /* Check whether the library should be initialized */
  if (!g_initlib) blosc2_init();

  /* Check for a BLOSC_NTHREADS environment variable */
  envvar = getenv("BLOSC_NTHREADS");
  if (envvar != NULL) {
    errno = 0; /* To distinguish success/failure after call */
    nthreads = strtol(envvar, NULL, 10);
    if ((errno != EINVAL)) {
      if ((nthreads <= 0) || (nthreads > INT16_MAX)) {
        BLOSC_TRACE_ERROR("nthreads must be >= 1 and <= %d", INT16_MAX);
        return BLOSC2_ERROR_INVALID_PARAM;
      }
      result = blosc2_set_nthreads((int16_t) nthreads);
      if (result < 0) {
        return result;
      }
    }
  }

  /* Check for a BLOSC_NOLOCK environment variable.  It is important
     that this should be the last env var so that it can take the
     previous ones into account */
  envvar = getenv("BLOSC_NOLOCK");
  if (envvar != NULL) {
    dparams.nthreads = g_nthreads;
    dctx = blosc2_create_dctx(dparams);
    if (dctx == NULL) {
      BLOSC_TRACE_ERROR("Error while creating the decompression context");
      return BLOSC2_ERROR_NULL_POINTER;
    }
    result = blosc2_decompress_ctx(dctx, src, srcsize, dest, destsize);
    blosc2_free_ctx(dctx);
    return result;
  }

  blosc2_pthread_mutex_lock(&global_comp_mutex);

  result = blosc_run_decompression_with_context(
          g_global_context, src, srcsize, dest, destsize);

  blosc2_pthread_mutex_unlock(&global_comp_mutex);

  return result;
}


/* The public routine for decompression. */
int blosc1_decompress(const void* src, void* dest, size_t destsize) {
  return blosc2_decompress(src, INT32_MAX, dest, (int32_t)destsize);
}


/* Specific routine optimized for decompression a small number of
   items out of a compressed chunk.  This does not use threads because
   it would affect negatively to performance. */
int _blosc_getitem(blosc2_context* context, blosc_header* header, const void* src, int32_t srcsize,
                   int start, int nitems, void* dest, int32_t destsize) {
  uint8_t* _src = (uint8_t*)(src);  /* current pos for source buffer */
  uint8_t* _dest = (uint8_t*)(dest);
  int32_t ntbytes = 0;              /* the number of uncompressed bytes */
  int32_t bsize, bsize2, ebsize, leftoverblock;
  int32_t startb, stopb;
  int32_t stop;
  int32_t nitems_bytes;
  int64_t start64 = (int64_t)start;
  int64_t nitems64 = (int64_t)nitems;
  int64_t typesize64 = (int64_t)header->typesize;
  int64_t stop64;
  int64_t nitems_bytes64;
  int64_t start_bytes64;
  int64_t stop_bytes64;
  int j, rc;

  if (nitems == 0) {
    // We have nothing to do
    return 0;
  }
  if (nitems < 0) {
    BLOSC_TRACE_ERROR("`nitems` out of bounds.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }

  nitems_bytes64 = nitems64 * typesize64;
  if (nitems_bytes64 < 0 || nitems_bytes64 > INT32_MAX || nitems_bytes64 > destsize) {
    BLOSC_TRACE_ERROR("`nitems`*`typesize` out of dest bounds.");
    return BLOSC2_ERROR_WRITE_BUFFER;
  }
  nitems_bytes = (int32_t)nitems_bytes64;

  int32_t* bstarts = (int32_t*)(_src + context->header_overhead);

  /* Check region boundaries */
  start_bytes64 = start64 * typesize64;
  if ((start < 0) || (start_bytes64 < 0) || (start_bytes64 > header->nbytes)) {
    BLOSC_TRACE_ERROR("`start` out of bounds.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }

  stop64 = start64 + nitems64;
  if ((stop64 < 0) || (stop64 > INT32_MAX)) {
    BLOSC_TRACE_ERROR("`start`+`nitems` out of bounds.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  stop = (int32_t)stop64;

  stop_bytes64 = stop64 * typesize64;
  if ((stop_bytes64 < 0) || (stop_bytes64 > header->nbytes)) {
    BLOSC_TRACE_ERROR("`start`+`nitems` out of bounds.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }

  bool chunk_memcpyed = (header->flags & (uint8_t)BLOSC_MEMCPYED) != 0;
  if (!context->special_type && !chunk_memcpyed &&
      ((uint8_t *)(_src + srcsize) < (uint8_t *)(bstarts + context->nblocks))) {
    BLOSC_TRACE_ERROR("`bstarts` out of bounds.");
    return BLOSC2_ERROR_READ_BUFFER;
  }

  bool memcpyed = header->flags & (uint8_t)BLOSC_MEMCPYED;
  if (context->special_type) {
    // Fake a runlen as if its a memcpyed chunk
    memcpyed = true;
  }

  bool is_lazy = ((context->header_overhead == BLOSC_EXTENDED_HEADER_LENGTH) &&
                  (context->blosc2_flags & 0x08u) && !context->special_type);
  if (memcpyed && !is_lazy && !context->postfilter) {
    // Short-circuit for (non-lazy) memcpyed or special values
    ntbytes = nitems_bytes;
    switch (context->special_type) {
      case BLOSC2_SPECIAL_VALUE: {
        // The repeated value's width is cbytes minus the header, not the header
        // typesize byte (which is left unconstrained for special-value chunks).
        // Derive it the same way blosc_d() does so a crafted typesize cannot make
        // set_values() read past the end of the chunk.
        int32_t value_typesize = header->cbytes - context->header_overhead;
        rc = set_values(value_typesize, _src, _dest, ntbytes);
        if (rc < 0) {
          BLOSC_TRACE_ERROR("set_values failed");
          return BLOSC2_ERROR_DATA;
        }
        break;
      }
      case BLOSC2_SPECIAL_NAN:
        rc = set_nans(context->typesize, _dest, ntbytes);
        if (rc < 0) {
          BLOSC_TRACE_ERROR("set_nans failed");
          return BLOSC2_ERROR_DATA;
        }
        break;
      case BLOSC2_SPECIAL_ZERO:
        memset(_dest, 0, ntbytes);
        break;
      case BLOSC2_SPECIAL_UNINIT:
        // We do nothing here
        break;
      case BLOSC2_NO_SPECIAL:
        {
          int64_t src_offset64 = (int64_t)context->header_overhead + start_bytes64;
          int64_t src_stop64 = src_offset64 + nitems_bytes64;
          if ((src_offset64 < 0) || (src_stop64 < src_offset64) || (src_stop64 > srcsize)) {
            BLOSC_TRACE_ERROR("getitem memcpy source out of bounds.");
            return BLOSC2_ERROR_READ_BUFFER;
          }
          _src += (int32_t)src_offset64;
        }
        memcpy(_dest, _src, ntbytes);
        break;
      default:
        BLOSC_TRACE_ERROR("Unhandled special value case");
        BLOSC_ERROR(BLOSC2_ERROR_SCHUNK_SPECIAL);
    }
    return ntbytes;
  }

  ebsize = header->blocksize + header->typesize * (signed)sizeof(int32_t);
  struct thread_context* scontext = context->serial_context;
  /* Resize the temporaries in serial context if needed */
  if (header->blocksize > scontext->tmp_blocksize) {
    my_free(scontext->tmp);
    scontext->tmp_nbytes = (size_t)4 * ebsize;
    scontext->tmp = my_malloc(scontext->tmp_nbytes);
    BLOSC_ERROR_NULL(scontext->tmp, BLOSC2_ERROR_MEMORY_ALLOC);
    scontext->tmp2 = scontext->tmp + ebsize;
    scontext->tmp3 = scontext->tmp2 + ebsize;
    scontext->tmp4 = scontext->tmp3 + ebsize;
    scontext->tmp_blocksize = (int32_t)header->blocksize;
  }

  for (j = 0; j < context->nblocks; j++) {
    bsize = header->blocksize;
    leftoverblock = 0;
    if ((j == context->nblocks - 1) && (context->leftover > 0)) {
      bsize = context->leftover;
      leftoverblock = 1;
    }

    /* Compute start & stop for each block */
    startb = start * header->typesize - j * header->blocksize;
    stopb = stop * header->typesize - j * header->blocksize;
    if (stopb <= 0) {
      // We can exit as soon as this block is beyond stop
      break;
    }
    if (startb >= header->blocksize) {
      continue;
    }
    if (startb < 0) {
      startb = 0;
    }
    if (stopb > header->blocksize) {
      stopb = header->blocksize;
    }
    bsize2 = stopb - startb;

#if defined(HAVE_ZFP)
    if (context->compcode == BLOSC_CODEC_ZFP_FIXED_RATE) {
      scontext->zfp_cell_start = startb / context->typesize;
      scontext->zfp_cell_nitems = nitems;
    }
#endif /* HAVE_ZFP */

    /* Do the actual data copy */
    // Regular decompression.  Put results in tmp2.
    // If the block is aligned and the worst case fits in destination, let's avoid a copy
    bool get_single_block = ((startb == 0) && (bsize == nitems_bytes));
    uint8_t* tmp2 = get_single_block ? dest : scontext->tmp2;

    // If memcpyed we don't have a bstarts section (because it is not needed)
    int32_t src_offset = memcpyed ?
      context->header_overhead + j * header->blocksize : sw32_(bstarts + j);

    int32_t cbytes = blosc_d(context->serial_context, bsize, leftoverblock, memcpyed,
                             src, srcsize, src_offset, j,
                             tmp2, 0, scontext->tmp, scontext->tmp3);
    if (cbytes < 0) {
      ntbytes = cbytes;
      break;
    }
    if (scontext->zfp_cell_nitems > 0) {
      if (cbytes == bsize2) {
        memcpy((uint8_t *) dest, tmp2, (unsigned int) bsize2);
      } else if (cbytes == context->blocksize) {
        memcpy((uint8_t *) dest, tmp2 + scontext->zfp_cell_start * context->typesize, (unsigned int) bsize2);
        cbytes = bsize2;
      }
    } else if (!get_single_block) {
      /* Copy to destination */
      memcpy((uint8_t *) dest + ntbytes, tmp2 + startb, (unsigned int) bsize2);
    }
    ntbytes += bsize2;
  }

  scontext->zfp_cell_nitems = 0;

  if (ntbytes >= 0 && ntbytes != nitems_bytes) {
    // A partial decode must not look like a success: callers that only test for
    // a negative return would silently keep hold of an incompletely filled dest.
    BLOSC_TRACE_ERROR("Only %d bytes out of the %d requested could be decoded.",
                      ntbytes, nitems_bytes);
    return BLOSC2_ERROR_DATA;
  }

  return ntbytes;
}

int blosc2_getitem(const void* src, int32_t srcsize, int start, int nitems, void* dest, int32_t destsize) {
  blosc2_context context;
  int result;

  /* Minimally populate the context */
  memset(&context, 0, sizeof(blosc2_context));

  context.schunk = g_schunk;
  context.nthreads = 1;  // force a serial decompression; fixes #95

  /* Call the actual getitem function */
  result = blosc2_getitem_ctx(&context, src, srcsize, start, nitems, dest, destsize);

  /* Release resources */
  if (context.serial_context != NULL) {
    free_thread_context(context.serial_context);
  }
  return result;
}

/* Specific routine optimized for decompression a small number of
   items out of a compressed chunk.  Public non-contextual API. */
int blosc1_getitem(const void* src, int start, int nitems, void* dest) {
  return blosc2_getitem(src, INT32_MAX, start, nitems, dest, INT32_MAX);
}

/* Read and validate the chunk header for the getitem entry points below.
   read_chunk_header() already rejects a zero typesize, so on success
   header->typesize is in [1, BLOSC_MAX_TYPESIZE]. */
static int getitem_read_header(const void* src, int32_t srcsize, blosc_header* header) {
  int result = read_chunk_header((uint8_t *) src, srcsize, true, header);
  if (result < 0) {
    return result;
  }
  if (header->blosc2_flags2 & BLOSC2_VL_BLOCKS) {
    BLOSC_TRACE_ERROR("getitem is not supported for VL-block chunks.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  return 0;
}

/* Shared body of the getitem entry points.  `start` and `nitems` are counted in
   the typesize that `header` records. */
static int getitem_with_header(blosc2_context* context, blosc_header* header,
                               const void* src, int32_t srcsize,
                               int start, int nitems, void* dest, int32_t destsize) {
  /* Minimally populate the context */
  context->src = src;
  context->srcsize = srcsize;
  context->dest = dest;
  context->destsize = destsize;

  int result = blosc2_initialize_context_from_header(context, header);
  if (result < 0) {
    return result;
  }

  if (context->serial_context == NULL) {
    context->serial_context = create_thread_context(context, 0);
  }
  BLOSC_ERROR_NULL(context->serial_context, BLOSC2_ERROR_THREAD_CREATE);
  /* Call the actual getitem function */
  return _blosc_getitem(context, header, src, srcsize, start, nitems, dest, destsize);
}

int blosc2_getitem_ctx(blosc2_context* context, const void* src, int32_t srcsize,
    int start, int nitems, void* dest, int32_t destsize) {
  blosc_header header;
  int result = getitem_read_header(src, srcsize, &header);
  if (result < 0) {
    return result;
  }

  return getitem_with_header(context, &header, src, srcsize, start, nitems, dest, destsize);
}

int blosc2_getitem_bytes_ctx(blosc2_context* context, const void* src, int32_t srcsize,
    int32_t start, int32_t nbytes, void* dest, int32_t destsize) {
  blosc_header header;
  int result = getitem_read_header(src, srcsize, &header);
  if (result < 0) {
    return result;
  }

  if (start < 0 || nbytes < 0) {
    BLOSC_TRACE_ERROR("`start` and `nbytes` must not be negative.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }

  /* The typesize a chunk records is 1 whenever the original one exceeded
     BLOSC_MAX_TYPESIZE, so for wide types this conversion is a no-op and the
     alignment check below is vacuous.  That is the whole point of this entry
     point: the caller never has to know whether the cap kicked in. */
  int32_t typesize = header.typesize;
  if ((start % typesize != 0) || (nbytes % typesize != 0)) {
    BLOSC_TRACE_ERROR("`start` (%d) and `nbytes` (%d) must both be multiples of "
                      "the typesize stored in the chunk (%d).", start, nbytes, typesize);
    return BLOSC2_ERROR_INVALID_PARAM;
  }

  return getitem_with_header(context, &header, src, srcsize, start / typesize,
                             nbytes / typesize, dest, destsize);
}

int blosc2_decompress_block_ctx(blosc2_context* context, const void* src,
                                int32_t srcsize, int32_t nblock, void* dest,
                                int32_t destsize) {
  blosc_header header;
  int result = read_chunk_header((uint8_t *)src, srcsize, true, &header);
  if (result < 0) {
    return result;
  }
  if (header.blosc2_flags2 & BLOSC2_VL_BLOCKS) {
    BLOSC_TRACE_ERROR("block decompression is not supported for VL-block chunks.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }

  context->do_compress = 0;
  context->src = src;
  context->srcsize = srcsize;
  context->dest = dest;
  context->destsize = destsize;
  context->output_bytes = 0;
  context->vlblock_sources = NULL;
  context->vlblock_dests = NULL;
  if (context->blocknbytes != NULL) {
    free(context->blocknbytes);
    context->blocknbytes = NULL;
  }
  if (context->blockoffsets != NULL) {
    free(context->blockoffsets);
    context->blockoffsets = NULL;
  }
  if (context->blockcbytes != NULL) {
    free(context->blockcbytes);
    context->blockcbytes = NULL;
  }
  if (context->bspans != NULL) {
    free(context->bspans);
    context->bspans = NULL;
  }

  result = blosc2_initialize_context_from_header(context, &header);
  if (result < 0) {
    return result;
  }
  clear_context_decompression_dict(context);

  context->special_type = (header.blosc2_flags >> 4) & BLOSC2_SPECIAL_MASK;
  if (context->special_type > BLOSC2_SPECIAL_LASTID) {
    BLOSC_TRACE_ERROR("Unknown special values ID (%d) ", context->special_type);
    return BLOSC2_ERROR_DATA;
  }
  if (nblock < 0 || nblock >= context->nblocks) {
    BLOSC_TRACE_ERROR("`nblock` out of bounds.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }

  bool memcpyed = (header.flags & (uint8_t)BLOSC_MEMCPYED) != 0;
  if (context->special_type) {
    memcpyed = true;
  }
  if (!context->special_type && !memcpyed) {
    size_t bstarts_nbytes;
    size_t bstarts_end;
    if (context->nblocks < 0 ||
        !checked_mul_size((size_t)context->nblocks, sizeof(int32_t), &bstarts_nbytes) ||
        !checked_add_size((size_t)context->header_overhead, bstarts_nbytes, &bstarts_end) ||
        bstarts_end > (size_t)srcsize) {
      BLOSC_TRACE_ERROR("`bstarts` out of bounds.");
      return BLOSC2_ERROR_READ_BUFFER;
    }
  }

  int32_t bsize = context->blocksize;
  int32_t leftoverblock = 0;
  if ((nblock == context->nblocks - 1) && (context->leftover > 0)) {
    bsize = context->leftover;
    leftoverblock = 1;
  }
  if (destsize < bsize) {
    BLOSC_TRACE_ERROR("Destination is too small for block.");
    return BLOSC2_ERROR_WRITE_BUFFER;
  }

  if (context->serial_context == NULL) {
    context->serial_context = create_thread_context(context, 0);
  }
  BLOSC_ERROR_NULL(context->serial_context, BLOSC2_ERROR_THREAD_CREATE);
  context->serial_context->parent_context = context;

  int32_t ebsize = context->blocksize + context->typesize * (int32_t)sizeof(int32_t);
  if (context->blocksize > context->serial_context->tmp_blocksize) {
    my_free(context->serial_context->tmp);
    context->serial_context->tmp_nbytes = (size_t)4 * ebsize;
    context->serial_context->tmp = my_malloc(context->serial_context->tmp_nbytes);
    BLOSC_ERROR_NULL(context->serial_context->tmp, BLOSC2_ERROR_MEMORY_ALLOC);
    context->serial_context->tmp2 = context->serial_context->tmp + ebsize;
    context->serial_context->tmp3 = context->serial_context->tmp2 + ebsize;
    context->serial_context->tmp4 = context->serial_context->tmp3 + ebsize;
    context->serial_context->tmp_blocksize = context->blocksize;
  }

  int32_t* bstarts = (int32_t*)((uint8_t*)src + context->header_overhead);
  int32_t src_offset = memcpyed ?
      context->header_overhead + nblock * context->blocksize : sw32_(bstarts + nblock);
  int nbytes = blosc_d(context->serial_context, bsize, leftoverblock, memcpyed,
                       src, srcsize, src_offset, nblock,
                       (uint8_t*)dest, 0,
                       context->serial_context->tmp,
                       context->serial_context->tmp3);
  if (nbytes < 0) {
    return nbytes;
  }
  return bsize;
}

/* execute single compression/decompression job for a single thread_context */
#if defined(_WIN32)

/* Windows implementation: uses context fields directly (no job-group struct). */
static void t_blosc_do_job(void *ctxt)
{
  struct thread_context* thcontext = (struct thread_context*)ctxt;
  blosc2_context* context = thcontext->parent_context;
  int32_t cbytes;
  int32_t ntdest;
  int32_t tblocks;
  int32_t tblock;
  int32_t nblock_;
  int32_t bsize;
  int32_t leftoverblock;
  int32_t blocksize;
  int32_t ebsize;
  int32_t srcsize;
  bool compress = context->do_compress != 0;
  int32_t maxbytes;
  int32_t nblocks;
  int32_t leftover;
  int32_t leftover2;
  int32_t* bstarts;
  const uint8_t* src;
  uint8_t* dest;
  uint8_t* tmp;
  uint8_t* tmp2;
  uint8_t* tmp3;

  blocksize = context->blocksize;
  ebsize = scratch_ebsize(context, blocksize);
  maxbytes = context->destsize;
  nblocks = context->nblocks;
  leftover = context->leftover;
  bstarts = context->bstarts;
  src = context->src;
  srcsize = context->srcsize;
  dest = context->dest;

  /* Resize the temporaries if needed: a larger block or a codec with a
     larger per-stream expansion than whatever sized the current buffers
     (thread contexts move between jobs and codecs through the shared pool,
     so blocksize alone is not a sufficient key). */
  if ((size_t)4 * ebsize > thcontext->tmp_nbytes) {
    my_free(thcontext->tmp);
    thcontext->tmp_nbytes = (size_t)4 * ebsize;
    thcontext->tmp = my_malloc(thcontext->tmp_nbytes);
    thcontext->tmp2 = thcontext->tmp + ebsize;
    thcontext->tmp3 = thcontext->tmp2 + ebsize;
    thcontext->tmp4 = thcontext->tmp3 + ebsize;
    thcontext->tmp_blocksize = blocksize;
  }

  tmp = thcontext->tmp;
  tmp2 = thcontext->tmp2;
  tmp3 = thcontext->tmp3;

  bool vlblocks = (context->blosc2_flags2 & BLOSC2_VL_BLOCKS) != 0;
  bool memcpyed = context->header_flags & (uint8_t)BLOSC_MEMCPYED;
  if (!context->do_compress && context->special_type) {
    memcpyed = true;
  }

  bool static_schedule = (!compress || memcpyed) && context->block_maskout == NULL;
  if (static_schedule) {
    tblocks = nblocks / context->nthreads;
    leftover2 = nblocks % context->nthreads;
    tblocks = (leftover2 > 0) ? tblocks + 1 : tblocks;
    nblock_ = thcontext->tid * tblocks;
    tblock = nblock_ + tblocks;
    if (tblock > nblocks) {
      tblock = nblocks;
    }
  }
  else {
    blosc2_pthread_mutex_lock(&context->count_mutex);
    context->thread_nblock++;
    nblock_ = context->thread_nblock;
    blosc2_pthread_mutex_unlock(&context->count_mutex);
    tblock = nblocks;
  }

  leftoverblock = 0;
  while ((nblock_ < tblock) && (context->thread_giveup_code > 0)) {
    bsize = vlblocks ? context->blocknbytes[nblock_] : blocksize;
    leftoverblock = 0;
    if (!vlblocks && nblock_ == (nblocks - 1) && (leftover > 0)) {
      bsize = leftover;
      leftoverblock = 1;
    }
    if (compress) {
      if (memcpyed) {
        if (!context->prefilter) {
          memcpy(dest + context->header_overhead + nblock_ * blocksize,
                 src + nblock_ * blocksize, (unsigned int)bsize);
          cbytes = (int32_t)bsize;
        }
        else {
          cbytes = blosc_c(thcontext, bsize, leftoverblock, nblock_, 0,
                           ebsize,
                           vlblocks ? context->vlblock_sources[nblock_] : src,
                           vlblocks ? 0 : nblock_ * blocksize,
                           dest + context->header_overhead + nblock_ * blocksize,
                           tmp, tmp3);
        }
      }
      else {
        cbytes = blosc_c(thcontext, bsize, leftoverblock, nblock_, 0,
                         ebsize,
                         vlblocks ? context->vlblock_sources[nblock_] : src,
                         vlblocks ? 0 : nblock_ * blocksize,
                         tmp2, tmp, tmp3);
      }
    }
    else {
      if (context->special_type == BLOSC2_NO_SPECIAL && !memcpyed &&
          (srcsize < (int32_t)(context->header_overhead + (sizeof(int32_t) * nblocks)))) {
        cbytes = -1;
      }
      else {
        int32_t src_offset = memcpyed ?
            context->header_overhead + nblock_ * blocksize : sw32_(bstarts + nblock_);
        uint8_t *dest_block = (vlblocks && context->vlblock_dests != NULL) ? context->vlblock_dests[nblock_] : dest;
        int32_t dest_offset = (vlblocks && context->vlblock_dests != NULL) ? 0 :
                              (vlblocks ? context->blockoffsets[nblock_] : nblock_ * blocksize);
        cbytes = blosc_d(thcontext, bsize, leftoverblock, memcpyed,
                         src, srcsize, src_offset, nblock_,
                         dest_block, dest_offset, tmp, tmp2);
      }
    }

    if (context->thread_giveup_code <= 0) {
      break;
    }

    if (cbytes < 0) {
      blosc2_pthread_mutex_lock(&context->count_mutex);
      context->thread_giveup_code = cbytes;
      blosc2_pthread_mutex_unlock(&context->count_mutex);
      break;
    }

    if (compress && !memcpyed) {
      blosc2_pthread_mutex_lock(&context->count_mutex);
      ntdest = context->output_bytes;
      if (!(context->use_dict && context->dict_cdict == NULL)) {
        _sw32(bstarts + nblock_, (int32_t)ntdest);
      }
      if ((cbytes == 0) || (ntdest + cbytes > maxbytes)) {
        context->thread_giveup_code = 0;
        blosc2_pthread_mutex_unlock(&context->count_mutex);
        break;
      }
      context->thread_nblock++;
      nblock_ = context->thread_nblock;
      context->output_bytes += cbytes;
      blosc2_pthread_mutex_unlock(&context->count_mutex);
      memcpy(dest + ntdest, tmp2, (unsigned int)cbytes);
    }
    else if (static_schedule) {
      nblock_++;
    }
    else {
      blosc2_pthread_mutex_lock(&context->count_mutex);
      context->thread_nblock++;
      nblock_ = context->thread_nblock;
      context->output_bytes += cbytes;
      blosc2_pthread_mutex_unlock(&context->count_mutex);
    }
  }

  if (static_schedule) {
    blosc2_pthread_mutex_lock(&context->count_mutex);
    context->output_bytes = context->sourcesize;
    if (compress) {
      context->output_bytes += context->header_overhead;
    }
    blosc2_pthread_mutex_unlock(&context->count_mutex);
  }
}

#else  /* !_WIN32 */

static int ensure_thread_context_capacity(struct thread_context* thread_context, blosc2_context* context) {
  int32_t blocksize = context->blocksize;
  int32_t ebsize = scratch_ebsize(context, blocksize);

  /* The scratch must fit both a larger block and a codec with a larger
     per-stream expansion than whatever sized the current buffers (thread
     contexts move between jobs and codecs through the shared pool, so
     blocksize alone is not a sufficient key). */
  if ((size_t)4 * ebsize <= thread_context->tmp_nbytes) {
    return 0;
  }

  my_free(thread_context->tmp);
  thread_context->tmp_nbytes = (size_t)4 * ebsize;
  thread_context->tmp = my_malloc(thread_context->tmp_nbytes);
  BLOSC_ERROR_NULL(thread_context->tmp, BLOSC2_ERROR_MEMORY_ALLOC);
  thread_context->tmp2 = thread_context->tmp + ebsize;
  thread_context->tmp3 = thread_context->tmp2 + ebsize;
  thread_context->tmp4 = thread_context->tmp3 + ebsize;
  thread_context->tmp_blocksize = blocksize;
  return 0;
}

static int32_t claim_job_block(struct blosc_job_group *job) {
  int32_t nblock_;
  blosc2_pthread_mutex_lock(&job->mutex);
  nblock_ = ++job->next_block;
  blosc2_pthread_mutex_unlock(&job->mutex);
  return nblock_;
}

/* Non-Windows implementation: uses the job-group struct for thread coordination. */
static void t_blosc_do_job(void *ctxt) {
  struct thread_context* thcontext = (struct thread_context*)ctxt;
  blosc2_context* context = thcontext->parent_context;
  struct blosc_job_group* job = context->job;
  int32_t cbytes;
  int32_t ntdest;
  int32_t tblocks;
  int32_t tblock;
  int32_t nblock_;
  int32_t bsize;
  int32_t leftoverblock;
  int32_t blocksize;
  int32_t ebsize;
  int32_t srcsize;
  bool compress = context->do_compress != 0;
  int32_t maxbytes;
  int32_t nblocks;
  int32_t leftover;
  int32_t leftover2;
  int32_t* bstarts;
  const uint8_t* src;
  uint8_t* dest;
  uint8_t* tmp;
  uint8_t* tmp2;
  uint8_t* tmp3;

  blocksize = context->blocksize;
  ebsize = scratch_ebsize(context, blocksize);
  maxbytes = context->destsize;
  nblocks = context->nblocks;
  leftover = context->leftover;
  bstarts = context->bstarts;
  src = context->src;
  srcsize = context->srcsize;
  dest = context->dest;

  if (ensure_thread_context_capacity(thcontext, context) < 0) {
    blosc2_pthread_mutex_lock(&job->mutex);
    job->giveup_code = BLOSC2_ERROR_MEMORY_ALLOC;
    blosc2_pthread_mutex_unlock(&job->mutex);
    goto job_done;
  }

  tmp = thcontext->tmp;
  tmp2 = thcontext->tmp2;
  tmp3 = thcontext->tmp3;

  bool vlblocks = (context->blosc2_flags2 & BLOSC2_VL_BLOCKS) != 0;
  bool memcpyed = context->header_flags & (uint8_t)BLOSC_MEMCPYED;
  if (!context->do_compress && context->special_type) {
    memcpyed = true;
  }

  if (job->static_schedule) {
    tblocks = nblocks / context->nthreads;
    leftover2 = nblocks % context->nthreads;
    tblocks = (leftover2 > 0) ? tblocks + 1 : tblocks;
    nblock_ = thcontext->tid * tblocks;
    tblock = nblock_ + tblocks;
    if (tblock > nblocks) {
      tblock = nblocks;
    }
  }
  else {
    nblock_ = claim_job_block(job);
    tblock = nblocks;
  }

  leftoverblock = 0;
  while (nblock_ < tblock) {
    blosc2_pthread_mutex_lock(&job->mutex);
    if (job->giveup_code <= 0) {
      blosc2_pthread_mutex_unlock(&job->mutex);
      break;
    }
    blosc2_pthread_mutex_unlock(&job->mutex);

    bsize = vlblocks ? context->blocknbytes[nblock_] : blocksize;
    leftoverblock = 0;
    if (!vlblocks && nblock_ == (nblocks - 1) && (leftover > 0)) {
      bsize = leftover;
      leftoverblock = 1;
    }
    if (compress) {
      if (memcpyed) {
        if (!context->prefilter) {
          memcpy(dest + context->header_overhead + nblock_ * blocksize,
                 src + nblock_ * blocksize, (unsigned int) bsize);
          cbytes = (int32_t)bsize;
        }
        else {
          cbytes = blosc_c(thcontext, bsize, leftoverblock, nblock_, 0,
                           ebsize,
                           vlblocks ? context->vlblock_sources[nblock_] : src,
                           vlblocks ? 0 : nblock_ * blocksize,
                           dest + context->header_overhead + nblock_ * blocksize,
                           tmp, tmp3);
        }
      }
      else {
        cbytes = blosc_c(thcontext, bsize, leftoverblock, nblock_, 0,
                         ebsize,
                         vlblocks ? context->vlblock_sources[nblock_] : src,
                         vlblocks ? 0 : nblock_ * blocksize,
                         tmp2, tmp, tmp3);
      }
    }
    else {
      if (context->special_type == BLOSC2_NO_SPECIAL && !memcpyed &&
          (srcsize < (int32_t)(context->header_overhead + (sizeof(int32_t) * nblocks)))) {
        cbytes = -1;
      }
      else {
        int32_t src_offset = memcpyed ?
            context->header_overhead + nblock_ * blocksize : sw32_(bstarts + nblock_);
        uint8_t *dest_block = (vlblocks && context->vlblock_dests != NULL) ? context->vlblock_dests[nblock_] : dest;
        int32_t dest_offset = (vlblocks && context->vlblock_dests != NULL) ? 0 :
                              (vlblocks ? context->blockoffsets[nblock_] : nblock_ * blocksize);
        cbytes = blosc_d(thcontext, bsize, leftoverblock, memcpyed,
                         src, srcsize, src_offset, nblock_,
                         dest_block, dest_offset, tmp, tmp2);
      }
    }

    if (cbytes < 0) {
      blosc2_pthread_mutex_lock(&job->mutex);
      if (job->giveup_code > 0) {
        job->giveup_code = cbytes;
      }
      blosc2_pthread_mutex_unlock(&job->mutex);
      break;
    }

    blosc2_pthread_mutex_lock(&job->mutex);
    if (compress && !memcpyed) {
      ntdest = job->output_bytes;
      if (!(context->use_dict && context->dict_cdict == NULL)) {
        _sw32(bstarts + nblock_, (int32_t)ntdest);
      }
      if ((cbytes == 0) || (ntdest + cbytes > maxbytes)) {
        job->giveup_code = 0;
        blosc2_pthread_mutex_unlock(&job->mutex);
        break;
      }
      job->output_bytes += cbytes;
      blosc2_pthread_mutex_unlock(&job->mutex);
      memcpy(dest + ntdest, tmp2, (unsigned int)cbytes);
    }
    else {
      job->output_bytes += cbytes;
      blosc2_pthread_mutex_unlock(&job->mutex);
    }

    if (job->static_schedule) {
      nblock_++;
    }
    else {
      nblock_ = claim_job_block(job);
    }
  }

job_done:
  blosc2_pthread_mutex_lock(&job->mutex);
  job->blocks_completed++;
  if (--job->active_workers == 0) {
    if (job->static_schedule && job->giveup_code > 0) {
      job->output_bytes = context->sourcesize;
      if (compress) {
        job->output_bytes += context->header_overhead;
      }
    }
    if (context->thread_backend == BLOSC_BACKEND_CALLBACK) {
      job->completed = true;
      blosc2_pthread_cond_broadcast(&job->completion_cv);
    }
  }
  blosc2_pthread_mutex_unlock(&job->mutex);
}

#endif  /* _WIN32 */

static void job_group_init(struct blosc_job_group *job, blosc2_context *context) {
  memset(job, 0, sizeof(*job));
  job->context = context;
  job->next_block = -1;
  job->output_bytes = context->output_bytes;
  job->giveup_code = 1;
  job->dref_not_init = 1;
  bool compress = context->do_compress != 0;
  bool memcpyed = context->header_flags & (uint8_t)BLOSC_MEMCPYED;
  if (!compress && context->special_type) {
    memcpyed = true;
  }
  job->static_schedule = (!compress || memcpyed) && context->block_maskout == NULL;
  blosc2_pthread_mutex_init(&job->mutex, NULL);
  blosc2_pthread_mutex_init(&job->delta_mutex, NULL);
  blosc2_pthread_cond_init(&job->delta_cv, NULL);
  blosc2_pthread_cond_init(&job->completion_cv, NULL);
}

static void job_group_destroy(struct blosc_job_group *job) {
  blosc2_pthread_mutex_destroy(&job->mutex);
  blosc2_pthread_mutex_destroy(&job->delta_mutex);
  blosc2_pthread_cond_destroy(&job->delta_cv);
  blosc2_pthread_cond_destroy(&job->completion_cv);
}

static void* shared_pool_worker(void* arg) {
  struct thread_context* thcontext = (struct thread_context*)arg;
  struct blosc_shared_pool* pool = thcontext->owner_pool;

  while (1) {
    struct blosc_job_group* job = NULL;
    struct blosc_job_queue_entry* entry = NULL;
    blosc2_pthread_mutex_lock(&pool->mutex);
    while (!pool->shutdown && pool->job_queue_head == NULL) {
      blosc2_pthread_cond_wait(&pool->work_cv, &pool->mutex);
    }
    if (pool->shutdown) {
      blosc2_pthread_mutex_unlock(&pool->mutex);
      break;
    }
    entry = pool->job_queue_head;
    job = entry->job;
    pool->job_queue_head = entry->next;
    if (pool->job_queue_head == NULL) {
      pool->job_queue_tail = NULL;
    }
    blosc2_pthread_mutex_unlock(&pool->mutex);
    int32_t logical_tid = entry->logical_tid;
    my_free(entry);

    thcontext->parent_context = job->context;
    thcontext->tid = logical_tid;
    t_blosc_do_job(thcontext);
    thcontext->parent_context = NULL;

    /* Signal job completion BEFORE touching pool accounting.
     * The job struct is stack-allocated in parallel_blosc; the main thread
     * is allowed to destroy it as soon as completed==true is visible.
     * Decrementing pending_workers here (under job->mutex) guarantees that
     * every worker has finished with the job before the last decrement can
     * reach 0 and wake the main thread.  Doing the pool accounting afterwards
     * is safe because it no longer references the job. */
    blosc2_pthread_mutex_lock(&job->mutex);
    if (--job->pending_workers == 0) {
      job->completed = true;
      blosc2_pthread_cond_broadcast(&job->completion_cv);
    }
    blosc2_pthread_mutex_unlock(&job->mutex);

    blosc2_pthread_mutex_lock(&pool->mutex);
    pool->active_jobs--;
    if (pool->active_jobs == 0 && pool->context_refs == 0 && pool->job_queue_head == NULL) {
      blosc2_pthread_cond_broadcast(&pool->idle_cv);
    }
    blosc2_pthread_mutex_unlock(&pool->mutex);
  }

  destroy_thread_context(thcontext);
  return NULL;
}

static struct blosc_shared_pool* find_shared_pool_locked(int16_t nthreads) {
  struct blosc_shared_pool *pool = shared_pools;
  while (pool != NULL) {
    if (pool->nthreads == nthreads) {
      return pool;
    }
    pool = pool->next;
  }
  return NULL;
}

static int create_shared_pool(int16_t nthreads, struct blosc_shared_pool **pool_out) {
  int rc = 0;
  int rc2;
  int32_t contexts_init = 0;    // per-thread contexts successfully initialized
  int32_t threads_started = 0;  // worker threads successfully created
#if !defined(_WIN32)
  bool attr_inited = false;
#endif
  struct blosc_shared_pool *pool = (struct blosc_shared_pool *)my_malloc(sizeof(*pool));
  BLOSC_ERROR_NULL(pool, BLOSC2_ERROR_MEMORY_ALLOC);
  memset(pool, 0, sizeof(*pool));
  pool->nthreads = nthreads;
  blosc2_pthread_mutex_init(&pool->mutex, NULL);
  blosc2_pthread_cond_init(&pool->work_cv, NULL);
  blosc2_pthread_cond_init(&pool->idle_cv, NULL);
  pool->threads = (blosc2_pthread_t*)my_malloc(nthreads * sizeof(blosc2_pthread_t));
  if (pool->threads == NULL) { rc = BLOSC2_ERROR_MEMORY_ALLOC; goto error; }
  pool->thread_contexts = (struct thread_context*)my_malloc((size_t)nthreads * sizeof(struct thread_context));
  if (pool->thread_contexts == NULL) { rc = BLOSC2_ERROR_MEMORY_ALLOC; goto error; }
  memset(pool->thread_contexts, 0, (size_t)nthreads * sizeof(struct thread_context));
#if !defined(_WIN32)
  pthread_attr_init(&pool->ct_attr);
  pthread_attr_setdetachstate(&pool->ct_attr, PTHREAD_CREATE_JOINABLE);
  attr_inited = true;
#endif
  for (int32_t tid = 0; tid < nthreads; ++tid) {
    rc = init_thread_context(pool->thread_contexts + tid, NULL, tid);
    if (rc < 0) {
      goto error;
    }
    contexts_init++;
    pool->thread_contexts[tid].owner_pool = pool;
#if !defined(_WIN32)
    rc2 = blosc2_pthread_create(&pool->threads[tid], &pool->ct_attr, shared_pool_worker,
                                (void*)(pool->thread_contexts + tid));
#else
    rc2 = blosc2_pthread_create(&pool->threads[tid], NULL, shared_pool_worker,
                                (void*)(pool->thread_contexts + tid));
#endif
    if (rc2) {
      BLOSC_TRACE_ERROR("Return code from blosc2_pthread_create() is %d.\n\tError detail: %s\n", rc2, strerror(rc2));
      rc = BLOSC2_ERROR_THREAD_CREATE;
      goto error;
    }
    threads_started++;
  }
  *pool_out = pool;
  return 0;

error:
  // A worker frees its own thread context when it exits (see shared_pool_worker),
  // so signal shutdown and join the ones already started before freeing anything.
  if (threads_started > 0) {
    blosc2_pthread_mutex_lock(&pool->mutex);
    pool->shutdown = 1;
    blosc2_pthread_cond_broadcast(&pool->work_cv);
    blosc2_pthread_mutex_unlock(&pool->mutex);
    for (int32_t t = 0; t < threads_started; ++t) {
      void *status;
      blosc2_pthread_join(pool->threads[t], &status);
    }
  }
  // Contexts that were initialized but never got a running worker have no owner
  // to free them; tear those down here (the started ones did it themselves).
  for (int32_t t = threads_started; t < contexts_init; ++t) {
    destroy_thread_context(pool->thread_contexts + t);
  }
#if !defined(_WIN32)
  if (attr_inited) {
    pthread_attr_destroy(&pool->ct_attr);
  }
#endif
  if (pool->thread_contexts != NULL) {
    my_free(pool->thread_contexts);
  }
  if (pool->threads != NULL) {
    my_free(pool->threads);
  }
  blosc2_pthread_cond_destroy(&pool->idle_cv);
  blosc2_pthread_cond_destroy(&pool->work_cv);
  blosc2_pthread_mutex_destroy(&pool->mutex);
  my_free(pool);
  return rc;
}

static void destroy_shared_pool(struct blosc_shared_pool *pool) {
  void *status;

  blosc2_pthread_mutex_lock(&pool->mutex);
  pool->shutdown = 1;
  blosc2_pthread_cond_broadcast(&pool->work_cv);
  blosc2_pthread_mutex_unlock(&pool->mutex);

  for (int32_t t = 0; t < pool->nthreads; ++t) {
    blosc2_pthread_join(pool->threads[t], &status);
  }
#if !defined(_WIN32)
  pthread_attr_destroy(&pool->ct_attr);
#endif
  my_free(pool->threads);
  my_free(pool->thread_contexts);
  blosc2_pthread_cond_destroy(&pool->idle_cv);
  blosc2_pthread_cond_destroy(&pool->work_cv);
  blosc2_pthread_mutex_destroy(&pool->mutex);
  my_free(pool);
}

static int attach_shared_pool(blosc2_context *context) {
  struct blosc_shared_pool *pool;

  if (!g_initlib) blosc2_init();
  blosc2_pthread_mutex_lock(&pool_registry_mutex);
  pool = find_shared_pool_locked(context->nthreads);
  if (pool == NULL) {
    int rc = create_shared_pool(context->nthreads, &pool);
    if (rc < 0) {
      blosc2_pthread_mutex_unlock(&pool_registry_mutex);
      return rc;
    }
    pool->next = shared_pools;
    shared_pools = pool;
  }
  pool->context_refs++;
  blosc2_pthread_mutex_unlock(&pool_registry_mutex);

  context->thread_pool = pool;
  context->thread_backend = BLOSC_BACKEND_SHARED_POOL;
  context->threads_started = context->nthreads;
  context->pool_epoch = g_destroy_count;
  return 0;
}

#if defined(_WIN32)
/* Per-context worker thread for Windows (BLOSC_BACKEND_PER_CONTEXT).
 * Sleeps between jobs using a job_seq counter; wakes when main increments
 * job_seq and broadcasts jobs_ready.  The last worker to finish signals
 * jobs_done so main can return from parallel_blosc. */
static void* t_blosc_win(void* arg) {
  struct thread_context* thcontext = (struct thread_context*)arg;
  blosc2_context* context = thcontext->parent_context;

  blosc2_pthread_mutex_lock(&context->jobs_mutex);
  while (1) {
    /* Sleep until main posts a new job or signals shutdown. */
    while (!context->end_threads && thcontext->my_job_seq == context->job_seq) {
      blosc2_pthread_cond_wait(&context->jobs_ready, &context->jobs_mutex);
    }
    if (context->end_threads) {
      break;
    }
    thcontext->my_job_seq = context->job_seq;
    blosc2_pthread_mutex_unlock(&context->jobs_mutex);

    t_blosc_do_job(thcontext);

    blosc2_pthread_mutex_lock(&context->jobs_mutex);
    if (--context->active_workers == 0) {
      blosc2_pthread_cond_signal(&context->jobs_done);
    }
  }
  blosc2_pthread_mutex_unlock(&context->jobs_mutex);
  free_thread_context(thcontext);
  return NULL;
}

static int init_threadpool(blosc2_context *context) {
  int16_t nthreads = context->nthreads;

  blosc2_pthread_mutex_init(&context->count_mutex, NULL);
  blosc2_pthread_mutex_init(&context->delta_mutex, NULL);
  blosc2_pthread_cond_init(&context->delta_cv, NULL);
  blosc2_pthread_mutex_init(&context->jobs_mutex, NULL);
  blosc2_pthread_cond_init(&context->jobs_ready, NULL);
  blosc2_pthread_cond_init(&context->jobs_done, NULL);
  context->end_threads = 0;
  context->job_seq = 0;
  context->active_workers = 0;
  context->thread_giveup_code = 1;
  context->thread_nblock = -1;

  context->threads = (blosc2_pthread_t *)my_malloc((size_t)nthreads * sizeof(blosc2_pthread_t));
  if (context->threads == NULL) {
    goto oom_threads;
  }

  int16_t created = 0;
  for (int16_t tid = 0; tid < nthreads; tid++) {
    struct thread_context *thread_context = create_thread_context(context, tid);
    if (thread_context == NULL) {
      goto create_error;
    }
    thread_context->my_job_seq = 0;
    int rc = blosc2_pthread_create(&context->threads[tid], NULL, t_blosc_win, thread_context);
    if (rc != 0) {
      BLOSC_TRACE_ERROR("blosc2_pthread_create() failed: %d\n", rc);
      free_thread_context(thread_context);
      goto create_error;
    }
    created++;
  }

  context->thread_backend = BLOSC_BACKEND_PER_CONTEXT;
  context->threads_started = nthreads;
  return 0;

create_error:
  blosc2_pthread_mutex_lock(&context->jobs_mutex);
  context->end_threads = 1;
  blosc2_pthread_cond_broadcast(&context->jobs_ready);
  blosc2_pthread_mutex_unlock(&context->jobs_mutex);
  for (int16_t t = 0; t < created; t++) {
    blosc2_pthread_join(context->threads[t], NULL);
  }
  my_free(context->threads);
  context->threads = NULL;
oom_threads:
  blosc2_pthread_cond_destroy(&context->jobs_done);
  blosc2_pthread_cond_destroy(&context->jobs_ready);
  blosc2_pthread_mutex_destroy(&context->jobs_mutex);
  blosc2_pthread_cond_destroy(&context->delta_cv);
  blosc2_pthread_mutex_destroy(&context->delta_mutex);
  blosc2_pthread_mutex_destroy(&context->count_mutex);
  return BLOSC2_ERROR_THREAD_CREATE;
}
#endif  /* _WIN32 */


static int init_callback_threads(blosc2_context *context) {
  int32_t tid;

  blosc2_pthread_mutex_init(&context->count_mutex, NULL);
  blosc2_pthread_mutex_init(&context->delta_mutex, NULL);
  blosc2_pthread_cond_init(&context->delta_cv, NULL);
  context->thread_contexts = (struct thread_context *)my_malloc(
      context->nthreads * sizeof(struct thread_context));
  BLOSC_ERROR_NULL(context->thread_contexts, BLOSC2_ERROR_MEMORY_ALLOC);
  for (tid = 0; tid < context->nthreads; tid++) {
    init_thread_context(context->thread_contexts + tid, context, tid);
  }
  context->thread_backend = BLOSC_BACKEND_CALLBACK;
  context->threads_started = context->nthreads;
  return 0;
}

static int release_thread_backend(blosc2_context *context) {
  if (context->thread_backend == BLOSC_BACKEND_CALLBACK && context->threads_started > 0) {
    for (int32_t t = 0; t < context->threads_started; t++) {
      destroy_thread_context(context->thread_contexts + t);
    }
    my_free(context->thread_contexts);
    context->thread_contexts = NULL;
    blosc2_pthread_mutex_destroy(&context->count_mutex);
    blosc2_pthread_mutex_destroy(&context->delta_mutex);
    blosc2_pthread_cond_destroy(&context->delta_cv);
  }
#if defined(_WIN32)
  else if (context->thread_backend == BLOSC_BACKEND_PER_CONTEXT && context->threads_started > 0) {
    /* Signal all workers to exit. */
    blosc2_pthread_mutex_lock(&context->jobs_mutex);
    context->end_threads = 1;
    blosc2_pthread_cond_broadcast(&context->jobs_ready);
    blosc2_pthread_mutex_unlock(&context->jobs_mutex);

    for (int32_t t = 0; t < context->threads_started; t++) {
      blosc2_pthread_join(context->threads[t], NULL);
    }
    my_free(context->threads);
    context->threads = NULL;
    blosc2_pthread_cond_destroy(&context->jobs_done);
    blosc2_pthread_cond_destroy(&context->jobs_ready);
    blosc2_pthread_mutex_destroy(&context->jobs_mutex);
    blosc2_pthread_cond_destroy(&context->delta_cv);
    blosc2_pthread_mutex_destroy(&context->delta_mutex);
    blosc2_pthread_mutex_destroy(&context->count_mutex);
  }
#endif  /* _WIN32 */
  else if (context->thread_backend == BLOSC_BACKEND_SHARED_POOL && context->thread_pool != NULL) {
    struct blosc_shared_pool *pool = context->thread_pool;
    struct blosc_shared_pool **prev;
    bool destroy_pool = false;

    if (context->pool_epoch != g_destroy_count) {
      /* blosc2_destroy() already freed this pool and tore down pool_registry_mutex.
       * Just clear the dangling pointer; nothing else to do. */
      context->thread_pool = NULL;
      context->threads_started = 0;
      context->thread_backend = BLOSC_BACKEND_SERIAL;
      return 0;
    }

    blosc2_pthread_mutex_lock(&pool_registry_mutex);
    pool->context_refs--;
    if (pool->context_refs == 0) {
      /* Check pool-internal state under the pool's own mutex */
      blosc2_pthread_mutex_lock(&pool->mutex);
      bool idle = (pool->active_jobs == 0 && pool->job_queue_head == NULL);
      blosc2_pthread_mutex_unlock(&pool->mutex);
      if (idle) {
        prev = &shared_pools;
        while (*prev != NULL && *prev != pool) {
          prev = &(*prev)->next;
        }
        if (*prev == pool) {
          *prev = pool->next;
        }
        destroy_pool = true;
      }
    }
    blosc2_pthread_mutex_unlock(&pool_registry_mutex);
    if (destroy_pool) {
      destroy_shared_pool(pool);
    }
    context->thread_pool = NULL;
  }

  context->threads_started = 0;
  context->thread_backend = BLOSC_BACKEND_SERIAL;
  return 0;
}

static int parallel_blosc(blosc2_context* context) {
#if defined(_WIN32)
  /* Windows: per-context threads using WAIT_INIT/WAIT_FINISH barriers.
   * No job-group struct; workers read/write context fields directly. */
  context->job = NULL;
  context->thread_giveup_code = 1;
  context->thread_nblock = -1;

  if (context->thread_backend == BLOSC_BACKEND_CALLBACK) {
    threads_callback(threads_callback_data, t_blosc_do_job,
                     context->nthreads, sizeof(struct thread_context), (void*) context->thread_contexts);
  }
  else {
    /* BLOSC_BACKEND_PER_CONTEXT: post job to sleeping workers and wait. */
    blosc2_pthread_mutex_lock(&context->jobs_mutex);
    context->active_workers = context->nthreads;
    context->job_seq++;
    blosc2_pthread_cond_broadcast(&context->jobs_ready);
    while (context->active_workers > 0) {
      blosc2_pthread_cond_wait(&context->jobs_done, &context->jobs_mutex);
    }
    blosc2_pthread_mutex_unlock(&context->jobs_mutex);
  }

  if (context->thread_giveup_code <= 0) {
    return context->thread_giveup_code;
  }
  return (int)context->output_bytes;

#else  /* !_WIN32 */

  struct blosc_job_group job;

  job_group_init(&job, context);
  context->job = &job;

  if (context->thread_backend == BLOSC_BACKEND_CALLBACK) {
    blosc2_pthread_mutex_lock(&job.mutex);
    job.active_workers = context->nthreads;
    job.pending_workers = 0;
    blosc2_pthread_mutex_unlock(&job.mutex);
    threads_callback(threads_callback_data, t_blosc_do_job,
                     context->nthreads, sizeof(struct thread_context), (void*) context->thread_contexts);
  }
  else {
    struct blosc_shared_pool *pool = context->thread_pool;
    blosc2_pthread_mutex_lock(&pool->mutex);
    int32_t enqueued = 0;
    /* More workers than blocks cannot add useful parallel work. */
    int32_t workers = context->nthreads < context->nblocks ? context->nthreads : context->nblocks;
    for (int32_t tid = 0; tid < workers; ++tid) {
      struct blosc_job_queue_entry *entry = (struct blosc_job_queue_entry *)my_malloc(sizeof(*entry));
      if (entry == NULL) {
        /* Drain already-enqueued entries so they don't reference the
           stack-allocated job after we return. */
        struct blosc_job_queue_entry **pp = &pool->job_queue_head;
        while (*pp != NULL) {
          if ((*pp)->job == &job) {
            struct blosc_job_queue_entry *victim = *pp;
            *pp = victim->next;
            my_free(victim);
            pool->active_jobs--;
          } else {
            pp = &(*pp)->next;
          }
        }
        pool->job_queue_tail = NULL;
        /* Recompute tail */
        for (struct blosc_job_queue_entry *e = pool->job_queue_head; e != NULL; e = e->next) {
          pool->job_queue_tail = e;
        }
        blosc2_pthread_mutex_unlock(&pool->mutex);
        context->job = NULL;
        job_group_destroy(&job);
        return BLOSC2_ERROR_MEMORY_ALLOC;
      }
      memset(entry, 0, sizeof(*entry));
      entry->job = &job;
      entry->logical_tid = tid;
      if (pool->job_queue_tail != NULL) {
        pool->job_queue_tail->next = entry;
      }
      else {
        pool->job_queue_head = entry;
      }
      pool->job_queue_tail = entry;
      pool->active_jobs++;
      enqueued++;
    }
    /* Set active_workers to the actual number enqueued */
    blosc2_pthread_mutex_lock(&job.mutex);
    job.active_workers = enqueued;
    job.pending_workers = enqueued;
    blosc2_pthread_mutex_unlock(&job.mutex);
    /* Avoid waking idle pool workers that have no queue entry for this job. */
    if (enqueued < pool->nthreads) {
      for (int32_t i = 0; i < enqueued; ++i) {
        blosc2_pthread_cond_signal(&pool->work_cv);
      }
    }
    else {
      blosc2_pthread_cond_broadcast(&pool->work_cv);
    }
    blosc2_pthread_mutex_unlock(&pool->mutex);

    blosc2_pthread_mutex_lock(&job.mutex);
    while (!job.completed) {
      blosc2_pthread_cond_wait(&job.completion_cv, &job.mutex);
    }
    blosc2_pthread_mutex_unlock(&job.mutex);
  }

  context->job = NULL;
  context->output_bytes = job.output_bytes;
  context->thread_giveup_code = job.giveup_code;
  job_group_destroy(&job);

  if (context->thread_giveup_code <= 0) {
    return context->thread_giveup_code;
  }
  return (int)context->output_bytes;

#endif  /* _WIN32 */
}

int16_t blosc2_get_nthreads(void)
{
  int16_t nthreads;
  if (!g_initlib) {
    blosc2_init();
  }
  blosc2_pthread_mutex_lock(&global_comp_mutex);
  nthreads = g_nthreads;
  blosc2_pthread_mutex_unlock(&global_comp_mutex);
  return nthreads;
}

int16_t blosc2_set_nthreads(int16_t nthreads) {
  int16_t ret;          /* the previous number of threads */

  /* Check whether the library should be initialized */
  if (!g_initlib) blosc2_init();

  blosc2_pthread_mutex_lock(&global_comp_mutex);
  ret = g_nthreads;
  if (nthreads != ret) {
    int16_t old_new_nthreads = g_global_context->new_nthreads;
    int16_t old_nthreads = g_global_context->nthreads;
    g_nthreads = nthreads;
    g_global_context->new_nthreads = nthreads;
    int16_t ret2 = check_nthreads(g_global_context, true);
    if (ret2 < 0) {
      g_nthreads = ret;
      g_global_context->new_nthreads = old_new_nthreads;
      g_global_context->nthreads = old_nthreads;
      check_nthreads(g_global_context, true);
      blosc2_pthread_mutex_unlock(&global_comp_mutex);
      return ret2;
    }
  }
  blosc2_pthread_mutex_unlock(&global_comp_mutex);

  return ret;
}


const char* blosc1_get_compressor(void)
{
  const char* compname;
  if (!g_initlib) {
    blosc2_init();
  }
  blosc2_pthread_mutex_lock(&global_comp_mutex);
  blosc2_compcode_to_compname(g_compressor, &compname);
  blosc2_pthread_mutex_unlock(&global_comp_mutex);

  return compname;
}

int blosc1_set_compressor(const char* compname) {
  int code = blosc2_compname_to_compcode(compname);
  if (code >= BLOSC_LAST_CODEC) {
    BLOSC_TRACE_ERROR("User defined codecs cannot be set here. Use Blosc2 mechanism instead.");
    BLOSC_ERROR(BLOSC2_ERROR_CODEC_SUPPORT);
  }
  /* Check whether the library should be initialized */
  if (!g_initlib) blosc2_init();

  blosc2_pthread_mutex_lock(&global_comp_mutex);
  g_compressor = code;
  blosc2_pthread_mutex_unlock(&global_comp_mutex);

  return code;
}

void blosc2_set_delta(int dodelta) {
  /* Check whether the library should be initialized */
  if (!g_initlib) blosc2_init();

  blosc2_pthread_mutex_lock(&global_comp_mutex);
  g_delta = dodelta;
  blosc2_pthread_mutex_unlock(&global_comp_mutex);
}

const char* blosc2_list_compressors(void) {
  static int compressors_list_done = 0;
  static char ret[256];

  if (compressors_list_done) return ret;
  ret[0] = '\0';
  size_t _avail = sizeof(ret);
  char *_p = ret;
  /* Start with the first compressor name. */
  int _sw = snprintf(_p, _avail, "%s", BLOSC_BLOSCLZ_COMPNAME);
  if (_sw < 0) {
    ret[0] = '\0';
    compressors_list_done = 1;
    return ret;
  }
  if ((size_t)_sw >= _avail) {
    /* Truncated; ensure terminated and return */
    ret[sizeof(ret)-1] = '\0';
    compressors_list_done = 1;
    return ret;
  }
  _p += _sw; _avail -= (size_t)_sw;

#define APPEND_COMP(NAME) do { \
    if (_avail > 1) { \
      int __w = snprintf(_p, _avail, ",%s", (NAME)); \
      if (__w < 0) { break; } \
      if ((size_t)__w >= _avail) { _p += _avail - 1; _avail = 1; *_p = '\0'; break; } \
      _p += __w; _avail -= (size_t)__w; \
    } \
  } while(0)

  APPEND_COMP(BLOSC_LZ4_COMPNAME);
  APPEND_COMP(BLOSC_LZ4HC_COMPNAME);
#if defined(HAVE_ZLIB)
  APPEND_COMP(BLOSC_ZLIB_COMPNAME);
#endif /* HAVE_ZLIB */
#if defined(HAVE_ZSTD)
  APPEND_COMP(BLOSC_ZSTD_COMPNAME);
#endif /* HAVE_ZSTD */
#undef APPEND_COMP
  compressors_list_done = 1;
  return ret;
}


const char* blosc2_get_version_string(void) {
  return BLOSC2_VERSION_STRING;
}


int blosc2_get_complib_info(const char* compname, char** complib, char** version) {
  int clibcode;
  const char* clibname;
  const char* clibversion = "unknown";
  char sbuffer[256];

  clibcode = compname_to_clibcode(compname);
  clibname = clibcode_to_clibname(clibcode);

  /* complib version */
  if (clibcode == BLOSC_BLOSCLZ_LIB) {
    clibversion = BLOSCLZ_VERSION_STRING;
  }
  else if (clibcode == BLOSC_LZ4_LIB) {
    int _sn = snprintf(sbuffer, sizeof(sbuffer), "%d.%d.%d",
                       LZ4_VERSION_MAJOR, LZ4_VERSION_MINOR, LZ4_VERSION_RELEASE);
    if (_sn >= 0 && (size_t)_sn < sizeof(sbuffer)) {
      clibversion = sbuffer;
    }
  }
#if defined(HAVE_ZLIB)
  else if (clibcode == BLOSC_ZLIB_LIB) {
#ifdef ZLIB_COMPAT
    clibversion = ZLIB_VERSION;
#elif defined(HAVE_ZLIB_NG)
    clibversion = ZLIBNG_VERSION;
#else
    clibversion = ZLIB_VERSION;
#endif
  }
#endif /* HAVE_ZLIB */
#if defined(HAVE_ZSTD)
  else if (clibcode == BLOSC_ZSTD_LIB) {
    int _sn_zstd = snprintf(sbuffer, sizeof(sbuffer), "%d.%d.%d",
                            ZSTD_VERSION_MAJOR, ZSTD_VERSION_MINOR, ZSTD_VERSION_RELEASE);
    if (_sn_zstd >= 0 && (size_t)_sn_zstd < sizeof(sbuffer)) {
      clibversion = sbuffer;
    }
  }
#endif /* HAVE_ZSTD */

#ifdef _MSC_VER
  *complib = _strdup(clibname);
  *version = _strdup(clibversion);
#else
  *complib = strdup(clibname);
  *version = strdup(clibversion);
#endif
  return clibcode;
}

/* Return `nbytes`, `cbytes` and `blocksize` from a compressed buffer. */
void blosc1_cbuffer_sizes(const void* cbuffer, size_t* nbytes, size_t* cbytes, size_t* blocksize) {
  int32_t nbytes32, cbytes32, blocksize32;
  blosc2_cbuffer_sizes(cbuffer, &nbytes32, &cbytes32, &blocksize32);
  *nbytes = nbytes32;
  *cbytes = cbytes32;
  *blocksize = blocksize32;
}

int blosc2_cbuffer_sizes(const void* cbuffer, int32_t* nbytes, int32_t* cbytes, int32_t* blocksize) {
  blosc_header header;
  int rc = read_chunk_header((uint8_t *) cbuffer, BLOSC_MIN_HEADER_LENGTH, false, &header);
  if (rc < 0) {
    /* Return zeros if error reading header */
    memset(&header, 0, sizeof(header));
  }

  /* Read the interesting values */
  if (nbytes != NULL)
    *nbytes = header.nbytes;
  if (cbytes != NULL)
    *cbytes = header.cbytes;
  if (blocksize != NULL)
    *blocksize = header.blocksize;
  return rc;
}

int blosc1_cbuffer_validate(const void* cbuffer, size_t cbytes, size_t* nbytes) {
  int32_t header_cbytes;
  int32_t header_nbytes;
  if (cbytes < BLOSC_MIN_HEADER_LENGTH) {
    /* Compressed data should contain enough space for header */
    *nbytes = 0;
    return BLOSC2_ERROR_WRITE_BUFFER;
  }
  int rc = blosc2_cbuffer_sizes(cbuffer, &header_nbytes, &header_cbytes, NULL);
  if (rc < 0) {
    *nbytes = 0;
    return rc;
  }
  *nbytes = header_nbytes;
  if (header_cbytes != (int32_t)cbytes) {
    /* Compressed size from header does not match `cbytes` */
    *nbytes = 0;
    return BLOSC2_ERROR_INVALID_HEADER;
  }
  if (*nbytes > BLOSC2_MAX_BUFFERSIZE) {
    /* Uncompressed size is larger than allowed */
    *nbytes = 0;
    return BLOSC2_ERROR_MEMORY_ALLOC;
  }
  return 0;
}

/* Return `typesize` and `flags` from a compressed buffer. */
void blosc1_cbuffer_metainfo(const void* cbuffer, size_t* typesize, int* flags) {
  blosc_header header;
  int rc = read_chunk_header((uint8_t *) cbuffer, BLOSC_MIN_HEADER_LENGTH, false, &header);
  if (rc < 0) {
    *typesize = *flags = 0;
    return;
  }

  /* Read the interesting values */
  *flags = header.flags;
  *typesize = header.typesize;
}


/* Return version information from a compressed buffer. */
void blosc2_cbuffer_versions(const void* cbuffer, int* version, int* versionlz) {
  blosc_header header;
  int rc = read_chunk_header((uint8_t *) cbuffer, BLOSC_MIN_HEADER_LENGTH, false, &header);
  if (rc < 0) {
    *version = *versionlz = 0;
    return;
  }

  /* Read the version info */
  *version = header.version;
  *versionlz = header.versionlz;
}


/* Return the compressor library/format used in a compressed buffer. */
const char* blosc2_cbuffer_complib(const void* cbuffer) {
  blosc_header header;
  int clibcode;
  const char* complib;
  int rc = read_chunk_header((uint8_t *) cbuffer, BLOSC_MIN_HEADER_LENGTH, false, &header);
  if (rc < 0) {
    return NULL;
  }

  /* Read the compressor format/library info */
  clibcode = (header.flags & 0xe0) >> 5;
  complib = clibcode_to_clibname(clibcode);
  return complib;
}


/* Get the internal blocksize to be used during compression.  0 means
   that an automatic blocksize is computed internally. */
int blosc1_get_blocksize(void)
{
  int blocksize;
  if (!g_initlib) {
    blosc2_init();
  }
  blosc2_pthread_mutex_lock(&global_comp_mutex);
  blocksize = (int)g_force_blocksize;
  blosc2_pthread_mutex_unlock(&global_comp_mutex);
  return blocksize;
}


/* Force the use of a specific blocksize.  If 0, an automatic
   blocksize will be used (the default). */
void blosc1_set_blocksize(size_t blocksize) {
  if (!g_initlib) {
    blosc2_init();
  }
  blosc2_pthread_mutex_lock(&global_comp_mutex);
  g_force_blocksize = (int32_t)blocksize;
  blosc2_pthread_mutex_unlock(&global_comp_mutex);
}


/* Force the use of a specific split mode. */
void blosc1_set_splitmode(int mode)
{
  if (!g_initlib) {
    blosc2_init();
  }
  blosc2_pthread_mutex_lock(&global_comp_mutex);
  g_splitmode = mode;
  blosc2_pthread_mutex_unlock(&global_comp_mutex);
}


/* Set pointer to super-chunk.  If NULL, no super-chunk will be
   reachable (the default). */
void blosc_set_schunk(blosc2_schunk* schunk) {
  if (!g_initlib) {
    blosc2_init();
  }
  blosc2_pthread_mutex_lock(&global_comp_mutex);
  g_schunk = schunk;
  if (g_global_context != NULL) {
    g_global_context->schunk = schunk;
  }
  blosc2_pthread_mutex_unlock(&global_comp_mutex);
}

blosc2_io *blosc2_io_global = NULL;
blosc2_io_cb BLOSC2_IO_CB_DEFAULTS;
blosc2_io_cb BLOSC2_IO_CB_MMAP;

int _blosc2_register_io_cb(const blosc2_io_cb *io);

void blosc2_init(void) {
  /* Return if Blosc is already initialized */
  if (g_initlib) return;

  BLOSC2_IO_CB_DEFAULTS.id = BLOSC2_IO_FILESYSTEM;
  BLOSC2_IO_CB_DEFAULTS.name = "filesystem";
  BLOSC2_IO_CB_DEFAULTS.is_allocation_necessary = true;
  BLOSC2_IO_CB_DEFAULTS.open = (blosc2_open_cb) blosc2_stdio_open;
  BLOSC2_IO_CB_DEFAULTS.close = (blosc2_close_cb) blosc2_stdio_close;
  BLOSC2_IO_CB_DEFAULTS.size = (blosc2_size_cb) blosc2_stdio_size;
  BLOSC2_IO_CB_DEFAULTS.write = (blosc2_write_cb) blosc2_stdio_write;
  BLOSC2_IO_CB_DEFAULTS.read = (blosc2_read_cb) blosc2_stdio_read;
  BLOSC2_IO_CB_DEFAULTS.truncate = (blosc2_truncate_cb) blosc2_stdio_truncate;
  BLOSC2_IO_CB_DEFAULTS.destroy = (blosc2_destroy_cb) blosc2_stdio_destroy;

  _blosc2_register_io_cb(&BLOSC2_IO_CB_DEFAULTS);

  BLOSC2_IO_CB_MMAP.id = BLOSC2_IO_FILESYSTEM_MMAP;
  BLOSC2_IO_CB_MMAP.name = "filesystem_mmap";
  BLOSC2_IO_CB_MMAP.is_allocation_necessary = false;
  BLOSC2_IO_CB_MMAP.open = (blosc2_open_cb) blosc2_stdio_mmap_open;
  BLOSC2_IO_CB_MMAP.close = (blosc2_close_cb) blosc2_stdio_mmap_close;
  BLOSC2_IO_CB_MMAP.read = (blosc2_read_cb) blosc2_stdio_mmap_read;
  BLOSC2_IO_CB_MMAP.size = (blosc2_size_cb) blosc2_stdio_mmap_size;
  BLOSC2_IO_CB_MMAP.write = (blosc2_write_cb) blosc2_stdio_mmap_write;
  BLOSC2_IO_CB_MMAP.truncate = (blosc2_truncate_cb) blosc2_stdio_mmap_truncate;
  BLOSC2_IO_CB_MMAP.destroy = (blosc2_destroy_cb) blosc2_stdio_mmap_destroy;

  _blosc2_register_io_cb(&BLOSC2_IO_CB_MMAP);

  g_ncodecs = 0;
  g_nfilters = 0;
  g_ntuners = 0;

#if defined(HAVE_PLUGINS)
  #include "blosc2/blosc2-common.h"
  #include "blosc2/blosc2-stdio.h"
  register_codecs();
  register_filters();
  register_tuners();
#endif
  blosc2_pthread_mutex_init(&global_comp_mutex, NULL);
  blosc2_pthread_mutex_init(&pool_registry_mutex, NULL);
  /* Create a global context */
  g_global_context = (blosc2_context*)my_malloc(sizeof(blosc2_context));
  memset(g_global_context, 0, sizeof(blosc2_context));
  g_global_context->nthreads = g_nthreads;
  g_global_context->new_nthreads = g_nthreads;
  blosc2_pthread_mutex_init(&g_global_context->nchunk_mutex, NULL);
  g_initlib = 1;
}


int blosc2_free_resources(void) {
  /* Return if Blosc is not initialized */
  if (!g_initlib) return BLOSC2_ERROR_FAILURE;

  return release_thread_backend(g_global_context);
}


void blosc2_destroy(void) {
  /* Return if Blosc is not initialized */
  if (!g_initlib) return;

  blosc2_free_resources();
  g_initlib = 0;
  blosc2_free_ctx(g_global_context);

  /* Bump the epoch so any live context can detect its pool is now stale.
   * Do this before freeing the pools so that release_thread_backend callers
   * that race with us will take the "skip" path rather than locking the
   * soon-to-be-destroyed pool_registry_mutex. */
  g_destroy_count++;

  /* Tear down any remaining shared pools */
  struct blosc_shared_pool *pool = shared_pools;
  while (pool != NULL) {
    struct blosc_shared_pool *next = pool->next;
    destroy_shared_pool(pool);
    pool = next;
  }
  shared_pools = NULL;
  blosc2_pthread_mutex_destroy(&pool_registry_mutex);

  blosc2_pthread_mutex_destroy(&global_comp_mutex);
}


/* Contexts */

/* Create a context for compression */
blosc2_context* blosc2_create_cctx(blosc2_cparams cparams) {
  blosc2_context* context = (blosc2_context*)my_malloc(sizeof(blosc2_context));
  BLOSC_ERROR_NULL(context, NULL);

  /* Populate the context, using zeros as default values */
  memset(context, 0, sizeof(blosc2_context));
  context->do_compress = 1;   /* meant for compression */
  context->use_dict = cparams.use_dict;
  if (cparams.instr_codec) {
    context->blosc2_flags = BLOSC2_INSTR_CODEC;
  }

  for (int i = 0; i < BLOSC2_MAX_FILTERS; i++) {
    context->filters[i] = cparams.filters[i];
    context->filters_meta[i] = cparams.filters_meta[i];

    if (context->filters[i] >= BLOSC_LAST_FILTER && context->filters[i] <= BLOSC2_DEFINED_FILTERS_STOP) {
      BLOSC_TRACE_ERROR("filter (%d) is not yet defined",
                        context->filters[i]);
      free(context);
      return NULL;
    }
    if (context->filters[i] > BLOSC_LAST_REGISTERED_FILTER && context->filters[i] <= BLOSC2_GLOBAL_REGISTERED_FILTERS_STOP) {
      BLOSC_TRACE_ERROR("filter (%d) is not yet defined",
                        context->filters[i]);
      free(context);
      return NULL;
    }
  }

#if defined(HAVE_ZFP)
#include "blosc2/codecs-registry.h"
  if ((context->compcode >= BLOSC_CODEC_ZFP_FIXED_ACCURACY) && (context->compcode <= BLOSC_CODEC_ZFP_FIXED_RATE)) {
    for (int i = 0; i < BLOSC2_MAX_FILTERS; ++i) {
      if ((context->filters[i] == BLOSC_SHUFFLE) || (context->filters[i] == BLOSC_BITSHUFFLE)) {
        BLOSC_TRACE_ERROR("ZFP cannot be run in presence of SHUFFLE / BITSHUFFLE");
        return NULL;
      }
    }
  }
#endif /* HAVE_ZFP */

  /* Check for a BLOSC_SHUFFLE environment variable */
  int doshuffle = -1;
  char* envvar = getenv("BLOSC_SHUFFLE");
  if (envvar != NULL) {
    if (strcmp(envvar, "NOSHUFFLE") == 0) {
      doshuffle = BLOSC_NOSHUFFLE;
    }
    else if (strcmp(envvar, "SHUFFLE") == 0) {
      doshuffle = BLOSC_SHUFFLE;
    }
    else if (strcmp(envvar, "BITSHUFFLE") == 0) {
      doshuffle = BLOSC_BITSHUFFLE;
    }
    else {
      BLOSC_TRACE_WARNING("BLOSC_SHUFFLE environment variable '%s' not recognized\n", envvar);
    }
  }
  /* Check for a BLOSC_DELTA environment variable */
  int dodelta = BLOSC_NOFILTER;
  envvar = getenv("BLOSC_DELTA");
  if (envvar != NULL) {
    if (strcmp(envvar, "1") == 0) {
      dodelta = BLOSC_DELTA;
    } else if (strcmp(envvar, "0") == 0){
      dodelta = BLOSC_NOFILTER;
    }
    else {
      BLOSC_TRACE_WARNING("BLOSC_DELTA environment variable '%s' not recognized\n", envvar);
    }
  }
  /* Check for a BLOSC_TYPESIZE environment variable */
  context->typesize = cparams.typesize;
  envvar = getenv("BLOSC_TYPESIZE");
  if (envvar != NULL) {
    int32_t value;
    errno = 0; /* To distinguish success/failure after call */
    value = (int32_t) strtol(envvar, NULL, 10);
    if ((errno != EINVAL) && (value > 0)) {
      context->typesize = value;
    }
    else {
      BLOSC_TRACE_WARNING("BLOSC_TYPESIZE environment variable '%s' not recognized\n", envvar);
    }
  }
  build_filters(doshuffle, dodelta, context->typesize, context->filters);

  context->clevel = cparams.clevel;
  /* Check for a BLOSC_CLEVEL environment variable */
  envvar = getenv("BLOSC_CLEVEL");
  if (envvar != NULL) {
    int value;
    errno = 0; /* To distinguish success/failure after call */
    value = (int)strtol(envvar, NULL, 10);
    if ((errno != EINVAL) && (value >= 0)) {
      context->clevel = value;
    }
    else {
      BLOSC_TRACE_WARNING("BLOSC_CLEVEL environment variable '%s' not recognized\n", envvar);
    }
  }

  context->compcode = cparams.compcode;
  /* Check for a BLOSC_COMPRESSOR environment variable */
  envvar = getenv("BLOSC_COMPRESSOR");
  if (envvar != NULL) {
    int codec = blosc2_compname_to_compcode(envvar);
    if (codec >= BLOSC_LAST_CODEC) {
      BLOSC_TRACE_ERROR("User defined codecs cannot be set here. Use Blosc2 mechanism instead.");
      return NULL;
    }
    if (cparams.compcode2 != 0) {
      /* A chain fixes its inner codec; an env override must not silently swap it out. */
      BLOSC_TRACE_ERROR("BLOSC_COMPRESSOR cannot override the inner codec of a chain.");
      free(context);
      return NULL;
    }
    context->compcode = codec;
  }
  context->compcode_meta = cparams.compcode_meta;
  context->compcode2 = cparams.compcode2;
  /* The inner codec's expansion is not consulted here: the refusal lives in
     initialize_context_compression so that every write path reports it the
     same way.  (Expansion-declaring codecs are honored only as compcode2.) */
  context->codec2_max_expansion = find_codec_max_expansion(context->compcode2);

  context->blocksize = cparams.blocksize;
  /* Check for a BLOSC_BLOCKSIZE environment variable */
  envvar = getenv("BLOSC_BLOCKSIZE");
  if (envvar != NULL) {
    int32_t blocksize;
    errno = 0; /* To distinguish success/failure after call */
    blocksize = (int32_t) strtol(envvar, NULL, 10);
    if ((errno != EINVAL) && (blocksize > 0)) {
      context->blocksize = blocksize;
    }
    else {
      BLOSC_TRACE_WARNING("BLOSC_BLOCKSIZE environment variable '%s' not recognized\n", envvar);
    }
  }

  context->nthreads = cparams.nthreads;
  /* Check for a BLOSC_NTHREADS environment variable */
  envvar = getenv("BLOSC_NTHREADS");
  if (envvar != NULL) {
    errno = 0; /* To distinguish success/failure after call */
    int16_t nthreads = (int16_t) strtol(envvar, NULL, 10);
    if ((errno != EINVAL) && (nthreads > 0)) {
      context->nthreads = nthreads;
    }
    else {
      BLOSC_TRACE_WARNING("BLOSC_NTHREADS environment variable '%s' not recognized\n", envvar);
    }
  }
  context->new_nthreads = context->nthreads;

  context->splitmode = cparams.splitmode;
  /* Check for a BLOSC_SPLITMODE environment variable */
  envvar = getenv("BLOSC_SPLITMODE");
  if (envvar != NULL) {
    int32_t splitmode = -1;
    if (strcmp(envvar, "ALWAYS") == 0) {
      splitmode = BLOSC_ALWAYS_SPLIT;
    }
    else if (strcmp(envvar, "NEVER") == 0) {
      splitmode = BLOSC_NEVER_SPLIT;
    }
    else if (strcmp(envvar, "AUTO") == 0) {
      splitmode = BLOSC_AUTO_SPLIT;
    }
    else if (strcmp(envvar, "FORWARD_COMPAT") == 0) {
      splitmode = BLOSC_FORWARD_COMPAT_SPLIT;
    }
    else {
      BLOSC_TRACE_WARNING("BLOSC_SPLITMODE environment variable '%s' not recognized\n", envvar);
    }
    if (splitmode >= 0) {
      context->splitmode = splitmode;
    }
  }

  context->threads_started = 0;
  blosc2_pthread_mutex_init(&context->nchunk_mutex, NULL);
  context->schunk = cparams.schunk;

  if (cparams.prefilter != NULL) {
    context->prefilter = cparams.prefilter;
    context->preparams = (blosc2_prefilter_params*)my_malloc(sizeof(blosc2_prefilter_params));
    BLOSC_ERROR_NULL(context->preparams, NULL);
    memcpy(context->preparams, cparams.preparams, sizeof(blosc2_prefilter_params));
  }

  if (cparams.tuner_id <= 0) {
    cparams.tuner_id = g_tuner;
  } else {
    for (int i = 0; i < g_ntuners; ++i) {
      if (g_tuners[i].id == cparams.tuner_id) {
        if (g_tuners[i].init == NULL) {
          if (fill_tuner(&g_tuners[i]) < 0) {
            BLOSC_TRACE_ERROR("Could not load tuner %d.", g_tuners[i].id);
            return NULL;
          }
        }
        if (g_tuners[i].init(cparams.tuner_params, context, NULL) < 0) {
          BLOSC_TRACE_ERROR("Error in user-defined tuner %d init function\n", cparams.tuner_id);
          return NULL;
        }
        goto urtunersuccess;
      }
    }
    BLOSC_TRACE_ERROR("User-defined tuner %d not found\n", cparams.tuner_id);
    return NULL;
  }
  urtunersuccess:;

  context->tuner_id = cparams.tuner_id;

  context->codec_params = cparams.codec_params;
  memcpy(context->filter_params, cparams.filter_params, BLOSC2_MAX_FILTERS * sizeof(void*));

  return context;
}

/* Create a context for decompression */
blosc2_context* blosc2_create_dctx(blosc2_dparams dparams) {
  blosc2_context* context = (blosc2_context*)my_malloc(sizeof(blosc2_context));
  BLOSC_ERROR_NULL(context, NULL);

  /* Populate the context, using zeros as default values */
  memset(context, 0, sizeof(blosc2_context));
  context->do_compress = 0;   /* Meant for decompression */

  context->nthreads = dparams.nthreads;
  char* envvar = getenv("BLOSC_NTHREADS");
  if (envvar != NULL) {
    errno = 0; /* To distinguish success/failure after call */
    long nthreads = strtol(envvar, NULL, 10);
    if ((errno != EINVAL) && (nthreads > 0)) {
      context->nthreads = (int16_t) nthreads;
    }
  }
  context->new_nthreads = context->nthreads;

  context->threads_started = 0;
  context->block_maskout = NULL;
  context->block_maskout_nitems = 0;
  blosc2_pthread_mutex_init(&context->nchunk_mutex, NULL);
  context->schunk = dparams.schunk;
  context->compcode2 = dparams.compcode2;

  if (dparams.postfilter != NULL) {
    context->postfilter = dparams.postfilter;
    context->postparams = (blosc2_postfilter_params*)my_malloc(sizeof(blosc2_postfilter_params));
    BLOSC_ERROR_NULL(context->postparams, NULL);
    memcpy(context->postparams, dparams.postparams, sizeof(blosc2_postfilter_params));
  }

  return context;
}


void blosc2_free_ctx(blosc2_context* context) {
  if (g_initlib ||
      context->thread_backend == BLOSC_BACKEND_PER_CONTEXT ||
      context->thread_backend == BLOSC_BACKEND_CALLBACK) {
    release_thread_backend(context);
  }
  if (context->serial_context != NULL) {
    free_thread_context(context->serial_context);
  }
  blosc2_pthread_mutex_destroy(&context->nchunk_mutex);
  release_context_dict_buffer(context);
  if (context->dict_cdict != NULL) {
    if (context->compcode == BLOSC_LZ4) {
      LZ4_freeStream((LZ4_stream_t*)context->dict_cdict);
    } else if (context->compcode == BLOSC_LZ4HC) {
      LZ4_freeStreamHC((LZ4_streamHC_t*)context->dict_cdict);
    }
#ifdef HAVE_ZSTD
    else if (context->compcode == BLOSC_ZSTD) {
      ZSTD_freeCDict(context->dict_cdict);
    }
#endif
  }
  if (context->dict_ddict != NULL) {
#ifdef HAVE_ZSTD
    ZSTD_freeDDict(context->dict_ddict);
#endif
  }
  if (context->tuner_params != NULL) {
    int rc;
    if (context->tuner_id < BLOSC_LAST_TUNER && context->tuner_id == BLOSC_STUNE) {
      rc = blosc_stune_free(context);
    } else {
      for (int i = 0; i < g_ntuners; ++i) {
        if (g_tuners[i].id == context->tuner_id) {
          if (g_tuners[i].free == NULL) {
            if (fill_tuner(&g_tuners[i]) < 0) {
              BLOSC_TRACE_ERROR("Could not load tuner %d.", g_tuners[i].id);
              return;
            }
          }
          rc = g_tuners[i].free(context);
          goto urtunersuccess;
        }
      }
      BLOSC_TRACE_ERROR("User-defined tuner %d not found\n", context->tuner_id);
      return;
      urtunersuccess:;
    }
    if (rc < 0) {
      BLOSC_TRACE_ERROR("Error in user-defined tuner free function\n");
      return;
    }
  }
  /* May be needed if codec_params ever contains nested objects
  if (context->codec_params != NULL) {
    int rc;
    for (int i = 0; i < g_ncodecs; ++i) {
      if (g_codecs[i].compcode == context->compcode) {
        if (g_codecs[i].free == NULL) {
          // Dynamically load codec plugin
          if (fill_codec(&g_codecs[i]) < 0) {
            BLOSC_TRACE_ERROR("Could not load codec %d.", g_codecs[i].compcode);
            return BLOSC2_ERROR_CODEC_SUPPORT;
          }
        }
        if (g_codecs[i].free == NULL){
          // no free func, codec_params is simple
          my_free(context->codec_params);
        }
        else{ // has free function for codec_params (e.g. openzl)
        rc = g_codecs[i].free(context->codec_params);
          goto urcodecsuccess;
        }
      }
    }
      BLOSC_TRACE_ERROR("User-defined compressor codec %d not found", context->compcode);
      return BLOSC2_ERROR_CODEC_SUPPORT;
    urcodecsuccess:;
    if (rc < 0) {
      BLOSC_TRACE_ERROR("Error in user-defined codec free function\n");
      return;
    }
  }
  */
  if (context->prefilter != NULL) {
    my_free(context->preparams);
  }
  if (context->postfilter != NULL) {
    my_free(context->postparams);
  }

  if (context->block_maskout != NULL) {
    free(context->block_maskout);
  }
  if (context->blocknbytes != NULL) {
    free(context->blocknbytes);
  }
  if (context->blockoffsets != NULL) {
    free(context->blockoffsets);
  }
  if (context->blockcbytes != NULL) {
    free(context->blockcbytes);
  }
  my_free(context);
}


int blosc2_ctx_get_cparams(blosc2_context *ctx, blosc2_cparams *cparams) {
  cparams->compcode = ctx->compcode;
  cparams->compcode_meta = ctx->compcode_meta;
  cparams->compcode2 = ctx->compcode2;
  cparams->clevel = ctx->clevel;
  cparams->use_dict = ctx->use_dict;
  cparams->instr_codec = ctx->blosc2_flags & BLOSC2_INSTR_CODEC;
  cparams->typesize = ctx->typesize;
  cparams->nthreads = ctx->nthreads;
  cparams->blocksize = ctx->blocksize;
  cparams->splitmode = ctx->splitmode;
  cparams->schunk = ctx->schunk;
  for (int i = 0; i < BLOSC2_MAX_FILTERS; ++i) {
    cparams->filters[i] = ctx->filters[i];
    cparams->filters_meta[i] = ctx->filters_meta[i];
  }
  cparams->prefilter = ctx->prefilter;
  cparams->preparams = ctx->preparams;
  cparams->tuner_id = ctx->tuner_id;
  cparams->codec_params = ctx->codec_params;

  return BLOSC2_ERROR_SUCCESS;
}


int blosc2_ctx_get_dparams(blosc2_context *ctx, blosc2_dparams *dparams) {
  dparams->nthreads = ctx->nthreads;
  dparams->schunk = ctx->schunk;
  dparams->postfilter = ctx->postfilter;
  dparams->postparams = ctx->postparams;
  dparams->typesize = ctx->typesize;
  dparams->compcode2 = ctx->compcode2;

  return BLOSC2_ERROR_SUCCESS;
}


/* Set a maskout in decompression context */
int blosc2_set_maskout(blosc2_context *ctx, bool *maskout, int nblocks) {

  if (ctx->block_maskout != NULL) {
    // Get rid of a possible mask here
    free(ctx->block_maskout);
  }

  bool *maskout_ = malloc(nblocks);
  BLOSC_ERROR_NULL(maskout_, BLOSC2_ERROR_MEMORY_ALLOC);
  memcpy(maskout_, maskout, nblocks);
  ctx->block_maskout = maskout_;
  ctx->block_maskout_nitems = nblocks;

  return 0;
}


/* Create a chunk made of zeros */
int blosc2_chunk_zeros(blosc2_cparams cparams, const int32_t nbytes, void* dest, int32_t destsize) {
  if (destsize < BLOSC_EXTENDED_HEADER_LENGTH) {
    BLOSC_TRACE_ERROR("dest buffer is not long enough");
    return BLOSC2_ERROR_DATA;
  }

  if ((nbytes > 0) && (nbytes % cparams.typesize)) {
    BLOSC_TRACE_ERROR("nbytes must be a multiple of typesize");
    return BLOSC2_ERROR_DATA;
  }

  blosc_header header;
  blosc2_context* context = blosc2_create_cctx(cparams);
  if (context == NULL) {
    BLOSC_TRACE_ERROR("Error while creating the compression context");
    return BLOSC2_ERROR_NULL_POINTER;
  }
  if (context->compcode2 != 0) {
    /* Special values are materialized without the chain's outer codec; refuse. */
    blosc2_free_ctx(context);
    return BLOSC2_ERROR_CODEC_EXPANSION;
  }

  int error = initialize_context_compression(
          context, NULL, nbytes, dest, destsize,
          context->clevel, context->filters, context->filters_meta,
          context->typesize, context->compcode, context->blocksize,
          context->new_nthreads, context->nthreads, context->splitmode,
          context->tuner_id, context->tuner_params, context->schunk);
  if (error <= 0) {
    blosc2_free_ctx(context);
    return error;
  }

  memset(&header, 0, sizeof(header));
  header.version = BLOSC2_VERSION_FORMAT_STABLE;
  header.versionlz = BLOSC_BLOSCLZ_VERSION_FORMAT;
  header.flags = BLOSC_DOSHUFFLE | BLOSC_DOBITSHUFFLE;  // extended header
  header.typesize = context->typesize;
  header.nbytes = (int32_t)nbytes;
  header.blocksize = context->blocksize;
  header.cbytes = BLOSC_EXTENDED_HEADER_LENGTH;
  header.blosc2_flags = BLOSC2_SPECIAL_ZERO << 4;  // mark chunk as all zeros
  memcpy((uint8_t *)dest, &header, sizeof(header));

  blosc2_free_ctx(context);

  return BLOSC_EXTENDED_HEADER_LENGTH;
}


/* Create a chunk made of uninitialized values */
int blosc2_chunk_uninit(blosc2_cparams cparams, const int32_t nbytes, void* dest, int32_t destsize) {
  if (destsize < BLOSC_EXTENDED_HEADER_LENGTH) {
    BLOSC_TRACE_ERROR("dest buffer is not long enough");
    return BLOSC2_ERROR_DATA;
  }

  if (nbytes % cparams.typesize) {
    BLOSC_TRACE_ERROR("nbytes must be a multiple of typesize");
    return BLOSC2_ERROR_DATA;
  }

  blosc_header header;
  blosc2_context* context = blosc2_create_cctx(cparams);
  if (context == NULL) {
    BLOSC_TRACE_ERROR("Error while creating the compression context");
    return BLOSC2_ERROR_NULL_POINTER;
  }
  if (context->compcode2 != 0) {
    /* Special values are materialized without the chain's outer codec; refuse. */
    blosc2_free_ctx(context);
    return BLOSC2_ERROR_CODEC_EXPANSION;
  }
  int error = initialize_context_compression(
          context, NULL, nbytes, dest, destsize,
          context->clevel, context->filters, context->filters_meta,
          context->typesize, context->compcode, context->blocksize,
          context->new_nthreads, context->nthreads, context->splitmode,
          context->tuner_id, context->tuner_params, context->schunk);
  if (error <= 0) {
    blosc2_free_ctx(context);
    return error;
  }

  memset(&header, 0, sizeof(header));
  header.version = BLOSC2_VERSION_FORMAT_STABLE;
  header.versionlz = BLOSC_BLOSCLZ_VERSION_FORMAT;
  header.flags = BLOSC_DOSHUFFLE | BLOSC_DOBITSHUFFLE;  // extended header
  header.typesize = context->typesize;
  header.nbytes = (int32_t)nbytes;
  header.blocksize = context->blocksize;
  header.cbytes = BLOSC_EXTENDED_HEADER_LENGTH;
  header.blosc2_flags = BLOSC2_SPECIAL_UNINIT << 4;  // mark chunk as uninitialized
  memcpy((uint8_t *)dest, &header, sizeof(header));

  blosc2_free_ctx(context);

  return BLOSC_EXTENDED_HEADER_LENGTH;
}


/* Create a chunk made of nans */
int blosc2_chunk_nans(blosc2_cparams cparams, const int32_t nbytes, void* dest, int32_t destsize) {
  if (destsize < BLOSC_EXTENDED_HEADER_LENGTH) {
    BLOSC_TRACE_ERROR("dest buffer is not long enough");
    return BLOSC2_ERROR_DATA;
  }

  if (nbytes % cparams.typesize) {
    BLOSC_TRACE_ERROR("nbytes must be a multiple of typesize");
    return BLOSC2_ERROR_DATA;
  }

  blosc_header header;
  blosc2_context* context = blosc2_create_cctx(cparams);
  if (context == NULL) {
    BLOSC_TRACE_ERROR("Error while creating the compression context");
    return BLOSC2_ERROR_NULL_POINTER;
  }
  if (context->compcode2 != 0) {
    /* Special values are materialized without the chain's outer codec; refuse. */
    blosc2_free_ctx(context);
    return BLOSC2_ERROR_CODEC_EXPANSION;
  }

  int error = initialize_context_compression(
          context, NULL, nbytes, dest, destsize,
          context->clevel, context->filters, context->filters_meta,
          context->typesize, context->compcode, context->blocksize,
          context->new_nthreads, context->nthreads, context->splitmode,
          context->tuner_id, context->tuner_params, context->schunk);
  if (error <= 0) {
    blosc2_free_ctx(context);
    return error;
  }

  memset(&header, 0, sizeof(header));
  header.version = BLOSC2_VERSION_FORMAT_STABLE;
  header.versionlz = BLOSC_BLOSCLZ_VERSION_FORMAT;
  header.flags = BLOSC_DOSHUFFLE | BLOSC_DOBITSHUFFLE;  // extended header
  header.typesize = context->typesize;
  header.nbytes = (int32_t)nbytes;
  header.blocksize = context->blocksize;
  header.cbytes = BLOSC_EXTENDED_HEADER_LENGTH;
  header.blosc2_flags = BLOSC2_SPECIAL_NAN << 4;  // mark chunk as all NaNs
  memcpy((uint8_t *)dest, &header, sizeof(header));

  blosc2_free_ctx(context);

  return BLOSC_EXTENDED_HEADER_LENGTH;
}


/* Create a chunk made of repeated values */
int blosc2_chunk_repeatval(blosc2_cparams cparams, const int32_t nbytes,
                           void* dest, int32_t destsize, const void* repeatval) {
  if (destsize < BLOSC_EXTENDED_HEADER_LENGTH + cparams.typesize) {
    BLOSC_TRACE_ERROR("dest buffer is not long enough");
    return BLOSC2_ERROR_DATA;
  }

  if (nbytes % cparams.typesize) {
    BLOSC_TRACE_ERROR("nbytes must be a multiple of typesize");
    return BLOSC2_ERROR_DATA;
  }

  blosc_header header;
  blosc2_context* context = blosc2_create_cctx(cparams);
  if (context == NULL) {
    BLOSC_TRACE_ERROR("Error while creating the compression context");
    return BLOSC2_ERROR_NULL_POINTER;
  }
  if (context->compcode2 != 0) {
    /* Special values are materialized without the chain's outer codec; refuse. */
    blosc2_free_ctx(context);
    return BLOSC2_ERROR_CODEC_EXPANSION;
  }

  int error = initialize_context_compression(
          context, NULL, nbytes, dest, destsize,
          context->clevel, context->filters, context->filters_meta,
          context->typesize, context->compcode, context->blocksize,
          context->new_nthreads, context->nthreads, context->splitmode,
          context->tuner_id, context->tuner_params, context->schunk);
  if (error <= 0) {
    blosc2_free_ctx(context);
    return error;
  }

  memset(&header, 0, sizeof(header));
  header.version = BLOSC2_VERSION_FORMAT_STABLE;
  header.versionlz = BLOSC_BLOSCLZ_VERSION_FORMAT;
  header.flags = BLOSC_DOSHUFFLE | BLOSC_DOBITSHUFFLE;  // extended header
  header.typesize = context->typesize;
  header.nbytes = (int32_t)nbytes;
  header.blocksize = context->blocksize;
  header.cbytes = BLOSC_EXTENDED_HEADER_LENGTH + cparams.typesize;
  header.blosc2_flags = BLOSC2_SPECIAL_VALUE << 4;  // mark chunk as all repeated value
  memcpy((uint8_t *)dest, &header, sizeof(header));
  memcpy((uint8_t *)dest + sizeof(header), repeatval, cparams.typesize);

  blosc2_free_ctx(context);

  return BLOSC_EXTENDED_HEADER_LENGTH + cparams.typesize;
}


/* Register filters */

int register_filter_private(blosc2_filter *filter) {
    BLOSC_ERROR_NULL(filter, BLOSC2_ERROR_INVALID_PARAM);
    if (g_nfilters == UINT8_MAX) {
        BLOSC_TRACE_ERROR("Can not register more filters");
        return BLOSC2_ERROR_CODEC_SUPPORT;
    }
    if (filter->id < BLOSC2_GLOBAL_REGISTERED_FILTERS_START) {
        BLOSC_TRACE_ERROR("The id must be greater or equal than %d", BLOSC2_GLOBAL_REGISTERED_FILTERS_START);
        return BLOSC2_ERROR_FAILURE;
    }
    /* This condition can never be fulfilled
    if (filter->id > BLOSC2_USER_REGISTERED_FILTERS_STOP) {
        BLOSC_TRACE_ERROR("The id must be less than or equal to %d", BLOSC2_USER_REGISTERED_FILTERS_STOP);
        return BLOSC2_ERROR_FAILURE;
    }
    */

    for (uint64_t i = 0; i < g_nfilters; ++i) {
      if (g_filters[i].id == filter->id) {
        if (strcmp(g_filters[i].name, filter->name) != 0) {
          BLOSC_TRACE_ERROR("The filter (ID: %d) plugin is already registered with name: %s."
                            "  Choose another one !", filter->id, g_filters[i].name);
          return BLOSC2_ERROR_FAILURE;
        }
        else {
          // Already registered, so no more actions needed
          return BLOSC2_ERROR_SUCCESS;
        }
      }
    }

    blosc2_filter *filter_new = &g_filters[g_nfilters++];
    memcpy(filter_new, filter, sizeof(blosc2_filter));

    return BLOSC2_ERROR_SUCCESS;
}


int blosc2_register_filter(blosc2_filter *filter) {
  if (filter->id < BLOSC2_USER_REGISTERED_FILTERS_START) {
    BLOSC_TRACE_ERROR("The id must be greater or equal to %d", BLOSC2_USER_REGISTERED_FILTERS_START);
    return BLOSC2_ERROR_FAILURE;
  }

  return register_filter_private(filter);
}


/* Register codecs */

/* Sanity bound for the per-block expansion that a codec may declare.  Generous
   enough for any real wrapper codec (e.g. a 16-byte AEAD tag per block), low
   enough to catch garbage values coming from plugins that were not recompiled
   (and hence not zero-initialized) after the max_expansion field was added. */
#define BLOSC2_MAX_CODEC_EXPANSION (16 * 1024)

int register_codec_private(blosc2_codec *codec) {
    BLOSC_ERROR_NULL(codec, BLOSC2_ERROR_INVALID_PARAM);
    if (g_ncodecs == UINT8_MAX) {
      BLOSC_TRACE_ERROR("Can not register more codecs");
      return BLOSC2_ERROR_CODEC_SUPPORT;
    }
    if (codec->compcode < BLOSC2_GLOBAL_REGISTERED_CODECS_START) {
      BLOSC_TRACE_ERROR("The id must be greater or equal than %d", BLOSC2_GLOBAL_REGISTERED_CODECS_START);
      return BLOSC2_ERROR_FAILURE;
    }
    if (BLOSC2_CODEC_IS_ENCRYPTION(codec->compcode)) {
      // The 128-159 block is reserved for the core encryption codecs; only the core
      // library allocates ids inside it (see the comment at BLOSC2_CODEC_ENCRYPTION_LAST).
      // Nothing may register there through the generic paths; when the crypto milestone
      // lands, it adds its own dedicated registration path.
      BLOSC_TRACE_ERROR("The codec id %d is reserved for the core encryption codecs (%d-%d)",
                        codec->compcode, BLOSC2_CODEC_CHACHA20_POLY1305,
                        BLOSC2_CODEC_ENCRYPTION_LAST);
      return BLOSC2_ERROR_CODEC_PARAM;
    }
    if (codec->max_expansion < 0 || codec->max_expansion > BLOSC2_MAX_CODEC_EXPANSION) {
      BLOSC_TRACE_ERROR("Invalid codec max_expansion: %d (must be between 0 and %d)",
                        codec->max_expansion, BLOSC2_MAX_CODEC_EXPANSION);
      return BLOSC2_ERROR_CODEC_PARAM;
    }
    /* This condition can never be fulfilled
    if (codec->compcode > BLOSC2_USER_REGISTERED_CODECS_STOP) {
      BLOSC_TRACE_ERROR("The id must be less or equal to %d", BLOSC2_USER_REGISTERED_CODECS_STOP);
      return BLOSC2_ERROR_FAILURE;
    }
     */

    for (int i = 0; i < g_ncodecs; ++i) {
      if (g_codecs[i].compcode == codec->compcode) {
        if (strcmp(g_codecs[i].compname, codec->compname) != 0) {
          BLOSC_TRACE_ERROR("The codec (ID: %d) plugin is already registered with name: %s."
                            "  Choose another one !", codec->compcode, codec->compname);
          return BLOSC2_ERROR_CODEC_PARAM;
        }
        else {
          // Already registered, so no more actions needed
          return BLOSC2_ERROR_SUCCESS;
        }
      }
    }

    blosc2_codec *codec_new = &g_codecs[g_ncodecs++];
    memcpy(codec_new, codec, sizeof(blosc2_codec));

    return BLOSC2_ERROR_SUCCESS;
}


int blosc2_register_codec(blosc2_codec *codec) {
  if (codec->compcode < BLOSC2_USER_REGISTERED_CODECS_START) {
    BLOSC_TRACE_ERROR("The compcode must be greater or equal than %d", BLOSC2_USER_REGISTERED_CODECS_START);
    return BLOSC2_ERROR_CODEC_PARAM;
  }

  return register_codec_private(codec);
}


/* Register tuners */

int register_tuner_private(blosc2_tuner *tuner) {
  BLOSC_ERROR_NULL(tuner, BLOSC2_ERROR_INVALID_PARAM);
  if (g_ntuners == UINT8_MAX) {
    BLOSC_TRACE_ERROR("Can not register more tuners");
    return BLOSC2_ERROR_CODEC_SUPPORT;
  }
  if (tuner->id < BLOSC2_GLOBAL_REGISTERED_TUNER_START) {
    BLOSC_TRACE_ERROR("The id must be greater or equal than %d", BLOSC2_GLOBAL_REGISTERED_TUNER_START);
    return BLOSC2_ERROR_FAILURE;
  }

  for (int i = 0; i < g_ntuners; ++i) {
    if (g_tuners[i].id == tuner->id) {
      if (strcmp(g_tuners[i].name, tuner->name) != 0) {
        BLOSC_TRACE_ERROR("The tuner (ID: %d) plugin is already registered with name: %s."
                          "  Choose another one !", tuner->id, g_tuners[i].name);
        return BLOSC2_ERROR_FAILURE;
      }
      else {
        // Already registered, so no more actions needed
        return BLOSC2_ERROR_SUCCESS;
      }
    }
  }

  blosc2_tuner *tuner_new = &g_tuners[g_ntuners++];
  memcpy(tuner_new, tuner, sizeof(blosc2_tuner));

  return BLOSC2_ERROR_SUCCESS;
}


int blosc2_register_tuner(blosc2_tuner *tuner) {
  if (tuner->id < BLOSC2_USER_REGISTERED_TUNER_START) {
    BLOSC_TRACE_ERROR("The id must be greater or equal to %d", BLOSC2_USER_REGISTERED_TUNER_START);
    return BLOSC2_ERROR_FAILURE;
  }

  return register_tuner_private(tuner);
}


int _blosc2_register_io_cb(const blosc2_io_cb *io) {

  for (uint64_t i = 0; i < g_nio; ++i) {
    if (g_ios[i].id == io->id) {
      if (strcmp(g_ios[i].name, io->name) != 0) {
        BLOSC_TRACE_ERROR("The IO (ID: %d) plugin is already registered with name: %s."
                          "  Choose another one !", io->id, g_ios[i].name);
        return BLOSC2_ERROR_PLUGIN_IO;
      }
      else {
        // Already registered, so no more actions needed
        return BLOSC2_ERROR_SUCCESS;
      }
    }
  }

  blosc2_io_cb *io_new = &g_ios[g_nio++];
  memcpy(io_new, io, sizeof(blosc2_io_cb));

  return BLOSC2_ERROR_SUCCESS;
}

int blosc2_register_io_cb(const blosc2_io_cb *io) {
  BLOSC_ERROR_NULL(io, BLOSC2_ERROR_INVALID_PARAM);
  if (g_nio == UINT8_MAX) {
    BLOSC_TRACE_ERROR("Can not register more codecs");
    return BLOSC2_ERROR_PLUGIN_IO;
  }

  if (io->id < BLOSC2_IO_REGISTERED) {
    BLOSC_TRACE_ERROR("The compcode must be greater or equal than %d", BLOSC2_IO_REGISTERED);
    return BLOSC2_ERROR_PLUGIN_IO;
  }

  return _blosc2_register_io_cb(io);
}

blosc2_io_cb *blosc2_get_io_cb(uint8_t id) {
  // If g_initlib is not set by blosc2_init() this function will try to read
  // uninitialized memory. We should therefore always return NULL in that case
  if (!g_initlib) {
    return NULL;
  }
  for (uint64_t i = 0; i < g_nio; ++i) {
    if (g_ios[i].id == id) {
      return &g_ios[i];
    }
  }
  if (id == BLOSC2_IO_FILESYSTEM) {
    if (_blosc2_register_io_cb(&BLOSC2_IO_CB_DEFAULTS) < 0) {
      BLOSC_TRACE_ERROR("Error registering the default IO API");
      return NULL;
    }
    return blosc2_get_io_cb(id);
  }
  else if (id == BLOSC2_IO_FILESYSTEM_MMAP) {
    if (_blosc2_register_io_cb(&BLOSC2_IO_CB_MMAP) < 0) {
      BLOSC_TRACE_ERROR("Error registering the mmap IO API");
      return NULL;
    }
    return blosc2_get_io_cb(id);
  }
  return NULL;
}

void blosc2_unidim_to_multidim(uint8_t ndim, int64_t *shape, int64_t i, int64_t *index) {
  if (ndim == 0) {
    return;
  }
  assert(ndim <= B2ND_MAX_DIM);
  int64_t strides[B2ND_MAX_DIM];

  strides[ndim - 1] = 1;
  for (int j = ndim - 2; j >= 0; --j) {
      strides[j] = shape[j + 1] * strides[j + 1];
  }

  index[0] = i / strides[0];
  for (int j = 1; j < ndim; ++j) {
      index[j] = (i % strides[j - 1]) / strides[j];
  }
}

void blosc2_multidim_to_unidim(const int64_t *index, int8_t ndim, const int64_t *strides, int64_t *i) {
  *i = 0;
  for (int j = 0; j < ndim; ++j) {
    *i += index[j] * strides[j];
  }
}

int64_t blosc2_get_slice_nchunks(blosc2_schunk* schunk, int64_t *start, int64_t *stop, int64_t **chunks_idx) {
  BLOSC_ERROR_NULL(schunk, BLOSC2_ERROR_NULL_POINTER);
  if (blosc2_meta_exists(schunk, "b2nd") < 0) {
    // Try with a caterva metalayer; we are meant to be backward compatible with it
    if (blosc2_meta_exists(schunk, "caterva") < 0) {
      return schunk_get_slice_nchunks(schunk, *start, *stop, chunks_idx);
    }
  }

  b2nd_array_t *array;
  int rc = b2nd_from_schunk(schunk, &array);
  if (rc < 0) {
    BLOSC_TRACE_ERROR("Could not get b2nd array from schunk.");
    return rc;
  }
  int64_t nchunks = b2nd_get_slice_nchunks(array, start, stop, chunks_idx);
  array->sc = NULL; // Free only array struct
  b2nd_free(array);

  return nchunks;
}

blosc2_cparams blosc2_get_blosc2_cparams_defaults(void) {
  return BLOSC2_CPARAMS_DEFAULTS;
};

blosc2_dparams blosc2_get_blosc2_dparams_defaults(void) {
  return BLOSC2_DPARAMS_DEFAULTS;
};

blosc2_storage blosc2_get_blosc2_storage_defaults(void) {
  return BLOSC2_STORAGE_DEFAULTS;
};

blosc2_io blosc2_get_blosc2_io_defaults(void) {
  return BLOSC2_IO_DEFAULTS;
};

blosc2_stdio_mmap blosc2_get_blosc2_stdio_mmap_defaults(void) {
  return BLOSC2_STDIO_MMAP_DEFAULTS;
};

const char *blosc2_error_string(int error_code) {
  switch (error_code) {
    case BLOSC2_ERROR_FAILURE:
      return "Generic failure";
    case BLOSC2_ERROR_STREAM:
      return "Bad stream";
    case BLOSC2_ERROR_DATA:
      return "Invalid data";
    case BLOSC2_ERROR_MEMORY_ALLOC:
      return "Memory alloc/realloc failure";
    case BLOSC2_ERROR_READ_BUFFER:
      return "Not enough space to read";
    case BLOSC2_ERROR_WRITE_BUFFER:
      return "Not enough space to write";
    case BLOSC2_ERROR_CODEC_SUPPORT:
      return "Codec not supported";
    case BLOSC2_ERROR_CODEC_PARAM:
      return "Invalid parameter supplied to codec";
    case BLOSC2_ERROR_CODEC_DICT:
      return "Codec dictionary error";
    case BLOSC2_ERROR_VERSION_SUPPORT:
      return "Version not supported";
    case BLOSC2_ERROR_INVALID_HEADER:
      return "Invalid value in header";
    case BLOSC2_ERROR_INVALID_PARAM:
      return "Invalid parameter supplied to function";
    case BLOSC2_ERROR_FILE_READ:
      return "File read failure";
    case BLOSC2_ERROR_FILE_WRITE:
      return "File write failure";
    case BLOSC2_ERROR_FILE_OPEN:
      return "File open failure";
    case BLOSC2_ERROR_NOT_FOUND:
      return "Not found";
    case BLOSC2_ERROR_RUN_LENGTH:
      return "Bad run length encoding";
    case BLOSC2_ERROR_FILTER_PIPELINE:
      return "Filter pipeline error";
    case BLOSC2_ERROR_CHUNK_INSERT:
      return "Chunk insert failure";
    case BLOSC2_ERROR_CHUNK_APPEND:
      return "Chunk append failure";
    case BLOSC2_ERROR_CHUNK_UPDATE:
      return "Chunk update failure";
    case BLOSC2_ERROR_2GB_LIMIT:
      return "Sizes larger than 2gb not supported";
    case BLOSC2_ERROR_SCHUNK_COPY:
      return "Super-chunk copy failure";
    case BLOSC2_ERROR_FRAME_TYPE:
      return "Wrong type for frame";
    case BLOSC2_ERROR_FILE_TRUNCATE:
      return "File truncate failure";
    case BLOSC2_ERROR_LOCK:
      return "Frame lock failure";
    case BLOSC2_ERROR_THREAD_CREATE:
      return "Thread or thread context creation failure";
    case BLOSC2_ERROR_POSTFILTER:
      return "Postfilter failure";
    case BLOSC2_ERROR_FRAME_SPECIAL:
      return "Special frame failure";
    case BLOSC2_ERROR_SCHUNK_SPECIAL:
      return "Special super-chunk failure";
    case BLOSC2_ERROR_PLUGIN_IO:
      return "IO plugin error";
    case BLOSC2_ERROR_FILE_REMOVE:
      return "Remove file failure";
    case BLOSC2_ERROR_NULL_POINTER:
      return "Pointer is null";
    case BLOSC2_ERROR_INVALID_INDEX:
      return "Invalid index";
    case BLOSC2_ERROR_METALAYER_NOT_FOUND:
      return "Metalayer has not been found";
    case BLOSC2_ERROR_MAX_BUFSIZE_EXCEEDED:
      return "Maximum buffersize exceeded";
    case BLOSC2_ERROR_TUNER:
      return "Tuner failure";
    case BLOSC2_ERROR_CODEC_EXPANSION:
      return "Codec expansion contract violated";
    default:
      return "Unknown error";
  }
}
