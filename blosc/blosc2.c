/*********************************************************************
  Blosc - Blocked Shuffling and Compression Library

  Copyright (c) 2021  Blosc Development Team <blosc@blosc.org>
  https://blosc.org
  License: BSD 3-Clause (see LICENSE.txt)

  See LICENSE.txt for details about copyright and rights to use.
**********************************************************************/


#include "blosc2.h"
#include "blosc-private.h"
#include "blosc-checked.h"
#include "bytedelta.h"
#include "frame.h"
#include "prefetch.h"
#include "sframe.h"
#include "b2nd-private.h"
#include "schunk-private.h"

#if defined(USING_CMAKE)
  #include "config.h"
#endif /*  USING_CMAKE */
#if defined(HAVE_ZFP)
  #include "../plugins/codecs/zfp/blosc2-zfp.h"
#endif
#include "context.h"

#include "shuffle.h"
#include "delta.h"
#include "trunc-prec.h"
#include "blosclz.h"
#include "blizz.h"
#include "stune.h"
#include "blosc2/codecs-registry.h"
#include "blosc2/filters-registry.h"
#include "blosc2/tuners-registry.h"

#ifdef BLOSC_LZ4_FAST_RESET
#define LZ4_STATIC_LINKING_ONLY
#endif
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

/* SIMD for get_run(): SSE2 on x86, NEON on 64-bit ARM.  MSVC defines neither
   __SSE2__ nor __aarch64__, so its target macros are checked as well (x64,
   x86 with /arch:SSE2, ARM64).  ARM64EC defines _M_X64 but compiles to ARM64
   code; it keeps the scalar loop. */
#if (defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)) && \
    !defined(_M_ARM64EC)
  #define BLOSC_RUN_SSE2
  #include <emmintrin.h>
#elif (defined(__ARM_NEON) && defined(__aarch64__)) || defined(_M_ARM64)
  #define BLOSC_RUN_NEON
  #include <arm_neon.h>
#endif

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
#define BLOSC_STATE_UNINITIALIZED 0
#define BLOSC_STATE_INITIALIZED   1
#define BLOSC_STATE_TEARDOWN      2
static int g_initlib = BLOSC_STATE_UNINITIALIZED;   /* see g_init_lock */
static blosc2_schunk* g_schunk = NULL;   /* the pointer to super-chunk */

/* Threads can make their first Blosc call at the same time, and lazy
   initialization (calls without blosc2_init()) and dynamic plugins (loaded on
   first use, by the worker threads of a job) must give each of them the
   complete result of one initialization:
   - blosc2_init() and blosc2_destroy() run under g_init_lock, and so does a
     fork() (see atfork_prepare()), so nothing under g_init_lock may take a
     lock that another module holds across fork() (see blosc2_destroy());
   - dynamic plugins are loaded under g_plugin_lock (see fill_filter()), which
     a fork() does not take: loading can take long, and popen() can fork;
   - g_initlib and the plugin functions are also read without a lock, so they
     are stored with release and checked with acquire semantics: a thread that
     finds them set sees everything that was set up before.
   Both locks are statically initialized, so they work before blosc2_init(). */
#if defined(_WIN32)
static SRWLOCK g_init_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE g_init_cv = CONDITION_VARIABLE_INIT;
static SRWLOCK g_plugin_lock = SRWLOCK_INIT;
#define static_lock(l) AcquireSRWLockExclusive(l)
#define static_unlock(l) ReleaseSRWLockExclusive(l)
#else
static pthread_mutex_t g_init_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_init_cv = PTHREAD_COND_INITIALIZER;
static pthread_mutex_t g_plugin_lock = PTHREAD_MUTEX_INITIALIZER;
#define static_lock(l) pthread_mutex_lock(l)
#define static_unlock(l) pthread_mutex_unlock(l)
#endif

#if defined(_MSC_VER) && !defined(__clang__)
#define load_acquire_int(p) ReadAcquire((LONG volatile *)(p))
#define store_release_int(p, v) WriteRelease((LONG volatile *)(p), (v))
#define load_acquire_ptr(p) ReadPointerAcquire((PVOID volatile *)(p))
#define store_release_ptr(p, v) WritePointerRelease((PVOID volatile *)(p), (PVOID)(v))
#else
#define load_acquire_int(p) __atomic_load_n((p), __ATOMIC_ACQUIRE)
#define store_release_int(p, v) __atomic_store_n((p), (v), __ATOMIC_RELEASE)
#define load_acquire_ptr(p) __atomic_load_n((p), __ATOMIC_ACQUIRE)
#define store_release_ptr(p, v) __atomic_store_n((p), (v), __ATOMIC_RELEASE)
#endif

#if !defined(_WIN32)
static inline void blosc_cpu_pause(void) {
#if defined(__aarch64__) || defined(_M_ARM64)
  __asm__ __volatile__("isb" ::: "memory");
#elif defined(__x86_64__) || defined(__i386__)
  __asm__ __volatile__("pause" ::: "memory");
#endif
}
#endif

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
  int64_t next_block;
  int32_t active_workers;
  int32_t workers;
  int32_t pending_workers;
  int64_t output_bytes;
  int giveup_code;
  int dref_not_init;
  int32_t wait_state;  /* 0 = running, 1 = main_sleeping, 2 = done */
  bool static_schedule;
  bool completed;
  bool has_delta_sync;
  void (*generic_dojob)(void *);
  size_t generic_elsize;
  void *generic_jobdata;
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

/* How many thread pools that no context uses are kept for reuse */
#define BLOSC2_UNUSED_POOLS_MAX 2

struct blosc_shared_pool {
  int16_t nthreads;
  int32_t num_workers;               /* worker threads spawned (nthreads - 1; caller runs tid 0) */
  int32_t shutdown;
  int32_t context_refs;
  int32_t active_jobs;
  blosc2_pthread_t *threads;
  struct thread_context *thread_contexts;
  blosc2_pthread_mutex_t mutex;  /* guards shutdown, active_jobs and the job queue */
  blosc2_pthread_cond_t work_cv;
  struct blosc_job_queue_entry *job_queue_head;
  struct blosc_job_queue_entry *job_queue_tail;
  struct blosc_job_group *fast_job;  /* active single-caller fast-path job */
  int32_t fast_workers;              /* total slots for fast_job */
  int32_t fast_remaining;            /* atomic: unclaimed slots for fast_job */
  int32_t fast_in_use;               /* atomic: 0 or 1 exclusive ownership */
  int32_t queued_jobs;               /* atomic: entries currently in job_queue */
  int32_t sleeping_workers;          /* atomic: workers about to sleep / sleeping */
  struct blosc_shared_pool *next;
#if !defined(_WIN32)
  pthread_attr_t ct_attr;
#endif
};

// Forward declarations
static int init_callback_threads(blosc2_context *context);
static int release_thread_backend(blosc2_context *context);
#if defined(_WIN32)
static int init_threadpool(blosc2_context *context);
#else
static int attach_shared_pool(blosc2_context *context);
static _Thread_local unsigned shared_pool_worker_depth = 0;
static int run_parallel_shared_pool(int16_t nthreads, void (*dojob)(void *),
                                    size_t jobdata_elsize, void *jobdata);
#endif
static int parallel_blosc(blosc2_context* context);

/* global variable to change threading backend from Blosc-managed to caller-managed */
static blosc_threads_callback threads_callback = 0;
static void *threads_callback_data = 0;
/* Process-lifetime lock: late context releases must be able to check their
 * epoch even after blosc2_destroy().  Also guards shared_pools, context_refs,
 * next, and epoch changes; never destroyed or reinitialized by init/destroy. */
#if defined(_WIN32)
static SRWLOCK pool_registry_mutex = SRWLOCK_INIT;
#else
static pthread_mutex_t pool_registry_mutex = PTHREAD_MUTEX_INITIALIZER;
#endif
static struct blosc_shared_pool *shared_pools = NULL;
/* Incremented each time the pool registry is torn down: by blosc2_destroy(),
 * and in the child of a fork() (see atfork_child()).  Contexts store the epoch
 * at attach time; a mismatch means the pool they hold a pointer to has already
 * been freed, or has no threads in this process. */
static int32_t g_destroy_count = 0;  /* atomic reads outside the registry lock */

#if !defined(_WIN32)
/* Threads do not survive fork(): a child must neither use its parent's pools
 * nor join their workers or destroy what they wait on (that hangs or crashes),
 * so it starts with an empty registry and a new epoch (atfork_child()).  The
 * prepare handler holds g_init_lock, the global and the registry lock across
 * fork(), so a fork waits for a blosc2_init() / blosc2_destroy(), a global
 * operation or a registry change in another thread. */
static pthread_once_t atfork_once = PTHREAD_ONCE_INIT;
/* The parent's pools: never used or freed in the child, only kept reachable
 * so that leak checkers do not report them */
static struct blosc_shared_pool *forked_pools = NULL;

/* g_initlib cannot change while atfork_prepare() holds g_init_lock: the
   handlers below see the value it saw */
static void atfork_prepare(void) {
  static_lock(&g_init_lock);
  if (g_initlib != BLOSC_STATE_UNINITIALIZED) {
    blosc2_pthread_mutex_lock(&global_comp_mutex);
  }
  /* Late releases can take this lock even while the library is uninitialized. */
  static_lock(&pool_registry_mutex);
}

static void atfork_parent(void) {
  static_unlock(&pool_registry_mutex);
  if (g_initlib != BLOSC_STATE_UNINITIALIZED) {
    blosc2_pthread_mutex_unlock(&global_comp_mutex);
  }
  static_unlock(&g_init_lock);
}

static void atfork_child(void) {
  /* g_init_lock was locked in atfork_prepare(), and another thread may have
     held g_plugin_lock: new ones for this process (as in prefetch.c) */
  pthread_mutex_t unlocked = PTHREAD_MUTEX_INITIALIZER;
  g_init_lock = unlocked;
  g_plugin_lock = unlocked;
  pool_registry_mutex = unlocked;
  pthread_cond_t idle = PTHREAD_COND_INITIALIZER;
  g_init_cv = idle;
  /* A teardown paused outside g_init_lock has not touched the global
     resources yet, and its thread does not exist in this child. */
  if (g_initlib == BLOSC_STATE_TEARDOWN) {
    store_release_int(&g_initlib, BLOSC_STATE_INITIALIZED);
  }
  if (g_initlib != BLOSC_STATE_INITIALIZED) {
    return;
  }
  struct blosc_shared_pool **tail = &shared_pools;
  while (*tail != NULL) {
    tail = &(*tail)->next;
  }
  *tail = forked_pools;
  forked_pools = shared_pools;
  shared_pools = NULL;
  store_release_int(&g_destroy_count, load_acquire_int(&g_destroy_count) + 1);
  /* Locked in atfork_prepare(); new ones for this process (as in prefetch.c) */
  blosc2_pthread_mutex_init(&global_comp_mutex, NULL);
}

static void register_atfork(void) {
  if (pthread_atfork(atfork_prepare, atfork_parent, atfork_child) != 0) {
    BLOSC_TRACE_WARNING("pthread_atfork() failed: a fork()ed child may hang or crash with more than one thread");
  }
}
#endif  /* !_WIN32 */


/* non-threadsafe function should be called before any other Blosc function in
   order to change how threads are managed */
void blosc2_set_threads_callback(blosc_threads_callback callback, void *callback_data)
{
  threads_callback = callback;
  threads_callback_data = callback_data;
}

#if defined(_WIN32)
typedef struct {
  void (*dojob)(void *);
  void *jobdata;
} blosc2_parallel_job_data;

static void *blosc2_parallel_pthread_entry(void *arg) {
  blosc2_parallel_job_data *job = (blosc2_parallel_job_data *)arg;
  job->dojob(job->jobdata);
  return NULL;
}
#endif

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

#if defined(__EMSCRIPTEN__)
  /* A default Emscripten build without pthreads cannot create workers. Honor
   * the same callback contract by running every accepted logical job inline
   * and in order; callers keep their own reductions, ordering and budgets. */
  for (int16_t i = 0; i < nthreads; ++i) {
    dojob((uint8_t *)jobdata + (size_t)i * jobdata_elsize);
  }
  return BLOSC2_ERROR_SUCCESS;
#elif !defined(_WIN32)
  return run_parallel_shared_pool(nthreads, dojob, jobdata_elsize, jobdata);
#else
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
#endif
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
  if (strcmp(compname, BLOSC_BLIZZ_COMPNAME) == 0)
    return BLOSC_BLIZZ_LIB;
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
  if (clibcode == BLOSC_BLIZZ_LIB) return BLOSC_BLIZZ_LIBNAME;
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
  } else if (compcode == BLOSC_BLIZZ) {
    code = BLOSC_BLIZZ;
    name = BLOSC_BLIZZ_COMPNAME;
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
  else if (strcmp(compname, BLOSC_BLIZZ_COMPNAME) == 0) {
    code = BLOSC_BLIZZ;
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
    case BLOSC_BLIZZ: return BLOSC_BLIZZ_FORMAT;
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
    case BLOSC_BLIZZ:
      return BLOSC_BLIZZ_VERSION_FORMAT;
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
      if (thread_context->lz4_cstream == NULL) {
        return BLOSC2_ERROR_MEMORY_ALLOC;
      }
    }
    // Reset the thread stream to dict-only context before each block so that
    // each compressed block references only the dictionary (not prior blocks).
    // This ensures independent decompressibility with LZ4_decompress_safe_usingDict.
    LZ4_loadDict((LZ4_stream_t*)thread_context->lz4_cstream,
                 (const char*)context->dict_buffer, (int)context->dict_size);
    cbytes = LZ4_compress_fast_continue((LZ4_stream_t*)thread_context->lz4_cstream,
                                        input, output, (int)input_length, (int)maxout, accel);
  } else {
#ifdef BLOSC_LZ4_FAST_RESET
    if (thread_context->lz4_cstream == NULL) {
      thread_context->lz4_cstream = LZ4_createStream();
      if (thread_context->lz4_cstream == NULL) {
        return BLOSC2_ERROR_MEMORY_ALLOC;
      }
    }
    // Keep the same independent-block compressor and its small-input table
    // selection, but retain worker-local state instead of clearing a new table
    // for every stream. The streaming API chooses a different table for small
    // inputs, so keep the independent-block entry point here.
    cbytes = LZ4_compress_fast_extState_fastReset(thread_context->lz4_cstream,
        input, output, (int)input_length, (int)maxout, accel);
#else
    cbytes = LZ4_compress_fast(input, output, (int)input_length, (int)maxout, accel);
#endif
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
static int zstd_level(int clevel) {
  return clevel < 9 ? clevel * 2 - 1 : ZSTD_maxCLevel();
}

static int zstd_wrap_compress(struct thread_context* thread_context,
                              const char* input, size_t input_length,
                              char* output, size_t maxout, int clevel) {
  size_t code;
  blosc2_context* context = thread_context->parent_context;

  clevel = zstd_level(clevel);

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
                                char* output, size_t maxout, bool use_dict) {
  size_t code;
  blosc2_context* context = thread_context->parent_context;

  if (thread_context->zstd_dctx == NULL) {
    thread_context->zstd_dctx = ZSTD_createDCtx();
    BLOSC_ERROR_NULL(thread_context->zstd_dctx, BLOSC2_ERROR_MEMORY_ALLOC);
  }

  assert(!use_dict || context->dict_ddict != NULL);
  code = ZSTD_decompress_usingDDict(thread_context->zstd_dctx, output, maxout, input, compressed_length,
                                    use_dict ? context->dict_ddict : NULL);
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


/* The bytes that a SHUFFLE at position `i` of the pipeline groups: its meta, if not 0, or the typesize */
static int32_t shuffle_size(const blosc2_context* context, int i) {
  return context->filters_meta[i] == 0 ? context->typesize : context->filters_meta[i];
}

#if defined(BLOSC_FUSED_SHUFFLE_BYTEDELTA)
#define BLOSC_USE_FUSED_SHUFFLE_BYTEDELTA
/* Do not reinterpret legacy BYTEDELTA_BUGGY, mismatched grouping metadata or
 * meta=0 without a schunk: those must retain their existing behavior/errors. */
static int fused_shuffle_bytedelta_size(const blosc2_context *context, int i) {
  if (i < 0 || i + 1 >= BLOSC2_MAX_FILTERS || context->filters[i] != BLOSC_SHUFFLE ||
      context->filters[i + 1] != BLOSC_FILTER_BYTEDELTA) {
    return 0;
  }
  int delta_size = context->filters_meta[i + 1];
  if (delta_size == 0 && context->schunk != NULL) {
    delta_size = context->schunk->typesize;
  }
  int size = shuffle_size(context, i);
  return (size == 2 || size == 4 || size == 8) && size == delta_size &&
         shuffle_bytedelta_available() ? size : 0;
}
#endif


int do_nothing(const blosc2_context* context, int i, char cmode) {
  uint8_t filter = context->filters[i];
  if (filter == BLOSC_SHUFFLE) {
    // Shuffling single bytes is the identity, so skip it instead of copying the block
    return shuffle_size(context, i) == 1;
  }
  if (cmode == 'c') {
    return (filter == BLOSC_NOFILTER);
  } else {
    // TRUNC_PREC do not have to be applied during decompression
    return ((filter == BLOSC_NOFILTER) || (filter == BLOSC_TRUNC_PREC));
  }
}


int next_filter(const blosc2_context* context, int current_filter, char cmode) {
  for (int i = current_filter - 1; i >= 0; i--) {
    if (!do_nothing(context, i, cmode)) {
      return context->filters[i];
    }
  }
  return BLOSC_NOFILTER;
}


int last_filter(const blosc2_context* context, char cmode) {
  int last_index = -1;
  for (int i = BLOSC2_MAX_FILTERS - 1; i >= 0; i--) {
    if (!do_nothing(context, i, cmode))  {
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


/* LZ4 and LZ4HC share a decoder and therefore a chunk selector. */
static int secondary_selector(blosc2_second_codec codec) {
  switch (codec) {
    case BLOSC2_SECOND_CODEC_NONE: return BLOSC2_SECONDARY_NONE;
    case BLOSC2_SECOND_CODEC_BLOSCLZ: return BLOSC2_SECONDARY_BLOSCLZ;
    case BLOSC2_SECOND_CODEC_LZ4:
    case BLOSC2_SECOND_CODEC_LZ4HC: return BLOSC2_SECONDARY_LZ4;
    case BLOSC2_SECOND_CODEC_ZLIB: return BLOSC2_SECONDARY_ZLIB;
    case BLOSC2_SECOND_CODEC_ZSTD: return BLOSC2_SECONDARY_ZSTD;
    default: return BLOSC2_ERROR_CODEC_PARAM;
  }
}

static int check_secondary_format(uint8_t selector) {
  const char* name;
  switch (selector) {
    case BLOSC2_SECONDARY_NONE:
    case BLOSC2_SECONDARY_BLOSCLZ:
    case BLOSC2_SECONDARY_LZ4:
      return 0;
    case BLOSC2_SECONDARY_ZLIB:
    case BLOSC2_SECONDARY_ZSTD: {
      int codec = selector == BLOSC2_SECONDARY_ZLIB ? BLOSC_ZLIB : BLOSC_ZSTD;
      return blosc2_compcode_to_compname(codec, &name) < 0 ? BLOSC2_ERROR_CODEC_SUPPORT : 0;
    }
    default:
      return BLOSC2_ERROR_VERSION_SUPPORT;
  }
}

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
    /* Version 7 is the highest chunk format version this library can parse. */
    return BLOSC2_ERROR_VERSION_SUPPORT;
  }
  if (header->version >= BLOSC2_VERSION_FORMAT_STABLE &&
      (header->blosc2_flags2 & (uint8_t)~BLOSC2_FLAGS2_KNOWN) != 0) {
    /* Unknown optional feature bits in blosc2_flags2. */
    return BLOSC2_ERROR_VERSION_SUPPORT;
  }
  if (header->version < BLOSC2_VERSION_FORMAT_STABLE) {
    header->blosc2_flags2 &= (uint8_t)~BLOSC2_SECONDARY_MASK;
  }
  uint8_t secondary = header->blosc2_flags2 & BLOSC2_SECONDARY_MASK;
  if (secondary) {
    if (header->version != BLOSC2_VERSION_FORMAT_FLAGS) return BLOSC2_ERROR_VERSION_SUPPORT;
    int rc = check_secondary_format(secondary);
    if (rc < 0) return rc;
  }
  if (secondary && ((header->flags & BLOSC_MEMCPYED) || header->nbytes <= 0 ||
                    ((header->blosc2_flags >> 4) & BLOSC2_SPECIAL_MASK))) {
    return BLOSC2_ERROR_INVALID_HEADER;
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

/* Sort (bstart, index) pairs by bstart, for wrapped bspan reconstruction */
typedef struct { int32_t bstart; int32_t idx; } block_start_entry;
static int cmp_block_start(const void *a, const void *b) {
  int32_t ba = ((const block_start_entry *)a)->bstart;
  int32_t bb = ((const block_start_entry *)b)->bstart;
  return (ba > bb) - (ba < bb);
}


/* The effective outer-codec identity: an attached super-chunk's claim wins
   over the context (dparams) value. */
static int32_t wrap_codec_effective(const blosc2_context* context) {
  return (context->schunk != NULL && context->schunk->compcode2 != 0) ?
         context->schunk->compcode2 : context->compcode2;
}

static int blosc2_initialize_context_from_header(blosc2_context* context, blosc_header* header) {
  context->header_flags = header->flags;
  context->typesize = header->typesize;
  context->sourcesize = header->nbytes;
  context->header_blocksize = header->blocksize;
  context->blocksize = header->blocksize;
  context->blosc2_flags2 = header->blosc2_flags2;
  if (context->blosc2_flags2 & BLOSC2_WRAPPED) {
    context->codec2_max_expansion = find_codec_max_expansion(wrap_codec_effective(context));
  }
  context->blosc2_flags = header->blosc2_flags;
  context->compcode = header->flags >> 5;
  if (context->compcode == BLOSC_BLIZZ_FORMAT) {
    if (header->versionlz != BLOSC_BLIZZ_VERSION_FORMAT) {
      return BLOSC2_ERROR_VERSION_SUPPORT;
    }
    if (!((context->header_flags & BLOSC_DOSHUFFLE) &&
          (context->header_flags & BLOSC_DOBITSHUFFLE))) {
      return BLOSC2_ERROR_INVALID_HEADER;
    }
  }
  if (context->compcode == BLOSC_UDCODEC_FORMAT) {
    context->compcode = header->udcompcode;
  }
  /* The codec named by the chunk header must be a compressor: codecs that declare
     expansion are honored only as the outer codec of a wrapped chunk (compcode2). */
  if (find_codec_max_expansion(context->compcode) > 0) {
    BLOSC_TRACE_ERROR("Codec %d declares expansion and cannot decode as the inner codec.",
                      context->compcode);
    return BLOSC2_ERROR_CODEC_PARAM;
  }
  if ((context->blosc2_flags2 & BLOSC2_WRAPPED) != 0 &&
      ((header->blosc2_flags >> 4) & BLOSC2_SPECIAL_MASK) != 0) {
    /* A wrapped chunk goes through the outer codec; a special value would be
       materialized without ever invoking it (leaking the plaintext). */
    return BLOSC2_ERROR_CODEC_EXPANSION;
  }
  if ((context->blosc2_flags2 & BLOSC2_WRAPPED) != 0 &&
      (header->flags & BLOSC_MEMCPYED)) {
    /* A wrapped chunk must go through the outer codec; a memcpy'ed chunk stores plaintext. */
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

    // Chunks with special values cannot be lazy (as in blosc_d()), and their
    // value is read from the buffer, so the cbytes check below must apply
    is_lazy = (context->blosc2_flags & 0x08u) && !context->special_type;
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

  if ((header->blosc2_flags2 & (BLOSC2_WRAPPED | BLOSC2_SECONDARY_MASK)) != 0 &&
      (header->blosc2_flags2 & BLOSC2_VL_BLOCKS) == 0 && !is_lazy &&
      context->nblocks > 0 && context->src != NULL) {
    /* Derive context->bspans (per-block outer-codec spans, not stored in the chunk)
       from the sorted bstarts: a block ends where the next region starts, the last
       one at cbytes.  The walk rejects tilings that do not cover the block area exactly. */
    free(context->bspans);
    context->bspans = NULL;
    const int32_t* bstarts_p = (const int32_t*)(context->src + context->header_overhead);
    int64_t bstarts_end = context->header_overhead + 4LL * context->nblocks;
    if (header->blosc2_flags & BLOSC2_USEDICT) {
      if (bstarts_end + 4 > context->srcsize || bstarts_end + 4 > header->cbytes) return BLOSC2_ERROR_INVALID_HEADER;
      int32_t dict_size = sw32_(context->src + bstarts_end);
      if (dict_size <= 0 || dict_size > BLOSC2_MAXDICTSIZE) return BLOSC2_ERROR_CODEC_DICT;
      bstarts_end += 4 + dict_size;
    }
    if (context->srcsize < bstarts_end || bstarts_end > header->cbytes) {
      return BLOSC2_ERROR_INVALID_HEADER;
    }
    context->bspans = malloc((size_t)context->nblocks * sizeof(int32_t));
    BLOSC_ERROR_NULL(context->bspans, BLOSC2_ERROR_MEMORY_ALLOC);
    block_start_entry* entries = malloc((size_t)context->nblocks * sizeof(block_start_entry));
    if (entries == NULL) {
      free(context->bspans);
      context->bspans = NULL;
      return BLOSC2_ERROR_MEMORY_ALLOC;
    }
    for (int32_t i = 0; i < context->nblocks; i++) {
      entries[i].bstart = sw32_(bstarts_p + i);
      entries[i].idx = i;
    }
    qsort(entries, (size_t)context->nblocks, sizeof(block_start_entry), cmp_block_start);
    for (int32_t k = 0; k < context->nblocks; k++) {
      int32_t i = entries[k].idx;
      int32_t start = entries[k].bstart;
      int32_t end = (k + 1 < context->nblocks) ? entries[k + 1].bstart
                                              : header->cbytes;
      if ((k == 0 && start != bstarts_end) || start < bstarts_end ||
          end <= start || end > header->cbytes) {
        BLOSC_TRACE_ERROR("Invalid block tiling in wrapped chunk.");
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


/* dlsym() that treats a NULL name (unset in a plugin's `info`) as missing */
static void *plugin_dlsym(void *lib, const char *name) {
  return name == NULL ? NULL : dlsym(lib, name);
}


/* Dynamic plugins (registry entries without functions, like grok or btune):
   callers check a function with load_acquire_ptr() and, if it is NULL, call
   fill_*(), which loads the library once (see g_plugin_lock);
   load_*_locked() publish the functions only when all were found. */

static int load_filter_locked(blosc2_filter *filter) {
  char libpath[PATH_MAX];
  void *lib = load_lib(filter->name, libpath);
  if(lib == NULL) {
    BLOSC_TRACE_ERROR("Error while loading the library");
    return BLOSC2_ERROR_FAILURE;
  }

  filter_info *info = dlsym(lib, "info");
  if (info == NULL) {
    BLOSC_TRACE_ERROR("`info` symbol cannot be loaded from plugin `%s`", filter->name);
    dlclose(lib);
    return BLOSC2_ERROR_FAILURE;
  }
  void *forward = plugin_dlsym(lib, info->forward);
  void *backward = plugin_dlsym(lib, info->backward);

  if (forward == NULL || backward == NULL){
    BLOSC_TRACE_ERROR("Wrong library loaded");
    dlclose(lib);
    return BLOSC2_ERROR_FAILURE;
  }
  filter->forward = forward;
  store_release_ptr(&filter->backward, backward);

  return BLOSC2_ERROR_SUCCESS;
}


int fill_filter(blosc2_filter *filter) {
  int rc = BLOSC2_ERROR_SUCCESS;
  static_lock(&g_plugin_lock);
  /* Unless another thread loaded it meanwhile */
  if (filter->forward == NULL || filter->backward == NULL) {
    rc = load_filter_locked(filter);
  }
  static_unlock(&g_plugin_lock);
  return rc;
}


static int load_codec_locked(blosc2_codec *codec) {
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
  void *encoder = plugin_dlsym(lib, info->encoder);
  void *decoder = plugin_dlsym(lib, info->decoder);

  if (encoder == NULL || decoder == NULL) {
    BLOSC_TRACE_ERROR("encoder or decoder cannot be loaded from plugin `%s`", codec->compname);
    dlclose(lib);
    return BLOSC2_ERROR_FAILURE;
  }
  codec->encoder = encoder;
  store_release_ptr(&codec->decoder, decoder);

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


int fill_codec(blosc2_codec *codec) {
  int rc = BLOSC2_ERROR_SUCCESS;
  static_lock(&g_plugin_lock);
  /* Unless another thread loaded it meanwhile */
  if (codec->encoder == NULL || codec->decoder == NULL) {
    rc = load_codec_locked(codec);
  }
  static_unlock(&g_plugin_lock);
  return rc;
}


static int load_tuner_locked(blosc2_tuner *tuner) {
  char libpath[PATH_MAX] = {0};
  void *lib = load_lib(tuner->name, libpath);
  if(lib == NULL) {
    BLOSC_TRACE_ERROR("Error while loading the library");
    return BLOSC2_ERROR_FAILURE;
  }

  tuner_info *info = dlsym(lib, "info");
  if (info == NULL) {
    BLOSC_TRACE_ERROR("`info` symbol cannot be loaded from plugin `%s`", tuner->name);
    dlclose(lib);
    return BLOSC2_ERROR_FAILURE;
  }
  void *init = plugin_dlsym(lib, info->init);
  void *update = plugin_dlsym(lib, info->update);
  void *next_blocksize = plugin_dlsym(lib, info->next_blocksize);
  void *free_ = plugin_dlsym(lib, info->free);
  void *next_cparams = plugin_dlsym(lib, info->next_cparams);

  if (init == NULL || update == NULL || next_blocksize == NULL || free_ == NULL || next_cparams == NULL){
    BLOSC_TRACE_ERROR("Wrong library loaded");
    dlclose(lib);
    return BLOSC2_ERROR_FAILURE;
  }
  tuner->update = update;
  tuner->next_blocksize = next_blocksize;
  tuner->free = free_;
  tuner->next_cparams = next_cparams;
  store_release_ptr(&tuner->init, init);

  return BLOSC2_ERROR_SUCCESS;
}


int fill_tuner(blosc2_tuner *tuner) {
  int rc = BLOSC2_ERROR_SUCCESS;
  static_lock(&g_plugin_lock);
  /* Unless another thread loaded it meanwhile */
  if (tuner->init == NULL || tuner->update == NULL || tuner->next_blocksize == NULL || tuner->free == NULL ||
      tuner->next_cparams == NULL) {
    rc = load_tuner_locked(tuner);
  }
  static_unlock(&g_plugin_lock);
  return rc;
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
  if (context->blosc1_format) {
    header->version = BLOSC1_VERSION_FORMAT;
  }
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

/* Cycle buffers for the compression pipeline.  The input block is read-only
   (and the DELTA filter needs it unmodified as a reference), so it must never
   be recycled as a destination; ping-pong between the two scratch buffers. */
static void _cycle_buffers_forward(uint8_t **src, uint8_t **dest, uint8_t **tmp,
                                   const uint8_t *input) {
  uint8_t *prev_src = *src;
  *src = *dest;
  *dest = (prev_src == input) ? *tmp : prev_src;
}

/* The scratch for bit(un)shuffling a block: tmp4, which otherwise only holds
   the blocks of lazy chunks for the codec (blosc_d() reads them into it, or
   points its tmp3 into a memory map).  Moved up to a 16-byte boundary when
   tmp4, the last region of tmp, has room: misaligned, the SIMD routines are a
   few % slower.  NULL (bitshuffle() allocates one) if the block does not fit. */
static uint8_t* bitshuffle_scratch(struct thread_context* thread_context, int32_t bsize) {
  size_t offset = (size_t)(thread_context->tmp4 - thread_context->tmp);
  size_t shift = (16 - ((uintptr_t)thread_context->tmp4 & 15)) & 15;
  if (offset + shift + (size_t)bsize <= thread_context->tmp_nbytes) {
    return thread_context->tmp4 + shift;
  }
  if (offset + (size_t)bsize <= thread_context->tmp_nbytes) {
    return thread_context->tmp4;
  }
  return NULL;
}

/* Only an internal full-block generator can leave both Blizz scratch buffers free. */
static bool prefilter_writes_source(const blosc2_context* context, const void* src) {
  return context->prefilter_full_write && context->prefilter_source && context->prefilter_source == src;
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
    /* Legacy callbacks may leave bytes unwritten or accumulate into the output.
     * Only audited full-write callbacks may bypass this initialization. */
    if (!output_is_disposable && !context->prefilter_full_write) {
      memset(_dest, 0, output_size);
    }
    preparams.input = _src;
    /* A generator may keep its output in the source chunk for a raw retry. */
    bool generate = !memcpyed && prefilter_writes_source(context, src);
    preparams.output = generate ? context->prefilter_source + offset : _dest;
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
        return _dest;
      }
      BLOSC_TRACE_ERROR("Execution of prefilter function failed");
      return NULL;
    }

    if (memcpyed) {
      // No more filters are required
      return _dest;
    }
    if (!generate) _cycle_buffers_forward(&_src, &_dest, &_tmp, src + offset);
  }

  /* Process the filter pipeline */
  for (int i = 0; i < BLOSC2_MAX_FILTERS; i++) {
    int rc = BLOSC2_ERROR_SUCCESS;
    if (do_nothing(context, i, 'c')) {
      continue;
    }
#ifdef BLOSC_USE_FUSED_SHUFFLE_BYTEDELTA
    int fused_size = fused_shuffle_bytedelta_size(context, i);
    if (fused_size && shuffle_bytedelta_forward(_src, _dest, bsize, fused_size)) {
      i++;
      _cycle_buffers_forward(&_src, &_dest, &_tmp, src + offset);
      continue;
    }
#endif
    if (filters[i] <= BLOSC2_DEFINED_FILTERS_STOP) {
      switch (filters[i]) {
        case BLOSC_SHUFFLE:
          blosc2_shuffle(shuffle_size(context, i), bsize, _src, _dest);
          break;
        case BLOSC_BITSHUFFLE:
          if (context->blosc1_format && ((bsize / typesize) % 8) != 0) {
            // Format version 2 (Blosc1) only bit-shuffles blocks whose number of
            // elements is a multiple of 8; other blocks are stored unshuffled.
            memcpy(_dest, _src, (size_t)bsize);
          }
          else if (bitshuffle(typesize, bsize, _src, _dest, bitshuffle_scratch(thread_context, bsize)) < 0) {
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
          BLOSC_TRACE_ERROR("Filter %d not handled during compression\n", filters[i]);
          return NULL;
      }
    }
    else {
      // Look for the filters_meta in user filters and run it
      for (uint64_t j = 0; j < g_nfilters; ++j) {
        if (g_filters[j].id == filters[i]) {
          if (load_acquire_ptr(&g_filters[j].backward) == NULL) {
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

    // do_nothing() skipped the filters that leave the block as it is
    _cycle_buffers_forward(&_src, &_dest, &_tmp, src + offset);
  }
  return _src;
}


#if defined(BLOSCLZ_AVX2_ENABLED)
bool blosc_get_run_avx2(const uint8_t* ip, const uint8_t* ip_bound);
#endif

// Optimized version for detecting runs.  It compares 64 bytes per iteration
// with SSE2 or NEON (128 bytes with AVX2), then 8 bytes values wherever possible.
// Besides being faster, the wide loop keeps the speed independent of where the
// code lands: the 8-byte loop alone ran about 2x slower when it crossed a
// 64-byte boundary.
static bool get_run(const uint8_t* ip, const uint8_t* ip_bound) {
  uint8_t x = *ip;
  int64_t value, value2;
  /* Broadcast the value for every byte in a 64-bit register */
  memset(&value, x, 8);
#if defined(BLOSC_RUN_SSE2) || defined(BLOSC_RUN_NEON)
  if (ip_bound - ip >= 64) {
    /* Streams that are not runs mostly differ in their first bytes */
    memcpy(&value2, ip, 8);
    if (value != value2) {
      return false;
    }
  }
#endif
#if defined(BLOSCLZ_AVX2_ENABLED)
  if (ip_bound - ip >= 128 && blosc_cpu_has_avx2()) {
    return blosc_get_run_avx2(ip, ip_bound);
  }
#endif
#if defined(BLOSC_RUN_SSE2)
  const __m128i vx = _mm_set1_epi8((char)x);
  while (ip_bound - ip >= 64) {
    const __m128i* p = (const __m128i*)ip;
    __m128i eq01 = _mm_and_si128(_mm_cmpeq_epi8(_mm_loadu_si128(p), vx),
                                 _mm_cmpeq_epi8(_mm_loadu_si128(p + 1), vx));
    __m128i eq23 = _mm_and_si128(_mm_cmpeq_epi8(_mm_loadu_si128(p + 2), vx),
                                 _mm_cmpeq_epi8(_mm_loadu_si128(p + 3), vx));
    if (_mm_movemask_epi8(_mm_and_si128(eq01, eq23)) != 0xFFFF) {
      return false;
    }
    ip += 64;
  }
#elif defined(BLOSC_RUN_NEON)
  if (x == 0) {
    while (ip_bound - ip >= 128) {
      uint8x16_t d01 = vorrq_u8(vld1q_u8(ip), vld1q_u8(ip + 16));
      uint8x16_t d23 = vorrq_u8(vld1q_u8(ip + 32), vld1q_u8(ip + 48));
      uint8x16_t d45 = vorrq_u8(vld1q_u8(ip + 64), vld1q_u8(ip + 80));
      uint8x16_t d67 = vorrq_u8(vld1q_u8(ip + 96), vld1q_u8(ip + 112));
      if (vmaxvq_u32(vreinterpretq_u32_u8(vorrq_u8(vorrq_u8(d01, d23),
                                                  vorrq_u8(d45, d67)))) != 0) {
        return false;
      }
      ip += 128;
    }
    if (ip_bound - ip >= 64) {
      uint8x16_t d01 = vorrq_u8(vld1q_u8(ip), vld1q_u8(ip + 16));
      uint8x16_t d23 = vorrq_u8(vld1q_u8(ip + 32), vld1q_u8(ip + 48));
      if (vmaxvq_u32(vreinterpretq_u32_u8(vorrq_u8(d01, d23))) != 0) {
        return false;
      }
      ip += 64;
    }
  }
  else {
    const uint8x16_t vx = vdupq_n_u8(x);
    while (ip_bound - ip >= 128) {
      uint8x16_t d01 = vorrq_u8(veorq_u8(vld1q_u8(ip), vx), veorq_u8(vld1q_u8(ip + 16), vx));
      uint8x16_t d23 = vorrq_u8(veorq_u8(vld1q_u8(ip + 32), vx), veorq_u8(vld1q_u8(ip + 48), vx));
      uint8x16_t d45 = vorrq_u8(veorq_u8(vld1q_u8(ip + 64), vx), veorq_u8(vld1q_u8(ip + 80), vx));
      uint8x16_t d67 = vorrq_u8(veorq_u8(vld1q_u8(ip + 96), vx), veorq_u8(vld1q_u8(ip + 112), vx));
      if (vmaxvq_u32(vreinterpretq_u32_u8(vorrq_u8(vorrq_u8(d01, d23),
                                                  vorrq_u8(d45, d67)))) != 0) {
        return false;
      }
      ip += 128;
    }
    if (ip_bound - ip >= 64) {
      uint8x16_t d01 = vorrq_u8(veorq_u8(vld1q_u8(ip), vx), veorq_u8(vld1q_u8(ip + 16), vx));
      uint8x16_t d23 = vorrq_u8(veorq_u8(vld1q_u8(ip + 32), vx), veorq_u8(vld1q_u8(ip + 48), vx));
      if (vmaxvq_u32(vreinterpretq_u32_u8(vorrq_u8(d01, d23))) != 0) {
        return false;
      }
      ip += 64;
    }
  }
#endif
  while (ip < (ip_bound - 8)) {
    memcpy(&value2, ip, 8);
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


static int32_t secondary_bound(uint8_t selector, int32_t size) {
  if (selector == BLOSC2_SECONDARY_ZLIB || selector == BLOSC2_SECONDARY_ZSTD) {
    /* Wire bound, independent of the writer's library and compression strategy. */
    return size + size / 8 + 64;
  }
  return LZ4_compressBound(size);
}

/* Worst-case size of the per-thread scratch for one block: the block's inner
   content plus the outer codec's declared expansion when wrapping is active. */
static int32_t scratch_ebsize(blosc2_context* context, int32_t blocksize) {
  int32_t typesize = context != NULL ? context->typesize : 0;
  int32_t inner = blocksize + typesize * (int32_t)sizeof(int32_t);
  uint8_t secondary = context ? context->blosc2_flags2 & BLOSC2_SECONDARY_MASK : 0;
  if (secondary) {
    inner = 8 + secondary_bound(secondary, inner);  /* VL prefix and inner length */
  }
  return inner + (context ? context->codec2_max_expansion : 0);
}


/* Feed the complete inner bytes of one block through the outer codec of a wrapped chunk.
   Returns the outer cbytes or a negative error; never falls back to the legacy callback.
   `aad` (may be NULL) carries cleartext bytes the codec must authenticate with `input`. */
static int32_t blosc2_wrap_encode(blosc2_context* context, const uint8_t* input, int32_t input_len,
                                   uint8_t* output, int32_t output_len,
                                   const uint8_t* aad, int32_t aad_len, int32_t nblock) {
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
      params.meta = 0;  // the wrapper carries no per-call meta
      params.cparams = &cparams;
      params.dparams = NULL;
      params.chunk = context->src;
      params.nchunk = context->schunk != NULL ? context->schunk->current_nchunk : -1;
      params.nblock = nblock;
      params.nstream = 0;  // the outer codec wraps the whole block, not a stream inside it
      params.aad = aad;
      params.aad_len = aad_len;
      return g_codecs[i].encoder2(&params);
    }
  }
  BLOSC_TRACE_ERROR("Outer codec %d not found during wrapped compression", context->compcode2);
  return BLOSC2_ERROR_CODEC_SUPPORT;
}


/* Decode one block's span (the outer codec's output) back into the block's inner
   bytes, mirroring blosc2_wrap_encode; `aad` must be the same bytes handed to the
   encoder or authentication fails. */
static int32_t blosc2_wrap_decode(blosc2_context* context, const uint8_t* input, int32_t input_len,
                                   uint8_t* output, int32_t output_len,
                                   const uint8_t* aad, int32_t aad_len, int32_t nblock) {
  int32_t compcode2_eff = wrap_codec_effective(context);
  for (int i = 0; i < g_ncodecs; ++i) {
    if (g_codecs[i].compcode == compcode2_eff) {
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
      params.meta = 0;  // see blosc2_wrap_encode
      params.cparams = NULL;
      params.dparams = &dparams;
      params.chunk = context->src;
      params.nchunk = context->schunk != NULL ? context->schunk->current_nchunk : -1;
      params.nblock = nblock;
      params.nstream = 0;  // see blosc2_wrap_encode
      params.aad = aad;
      params.aad_len = aad_len;
      return g_codecs[i].decoder2(&params);
    }
  }
  BLOSC_TRACE_ERROR("Outer codec %d not found during wrapped decompression", compcode2_eff);
  return BLOSC2_ERROR_CODEC_SUPPORT;
}


static int compress_secondary_block(blosc2_context* ctx, const char* input, int32_t len,
                                    char* output, int32_t cap) {
  switch (ctx->second_codec) {
    case BLOSC2_SECOND_CODEC_BLOSCLZ:
      return blosclz_compress(ctx->clevel, input, len, output, cap < len ? cap : len, ctx);
    case BLOSC2_SECOND_CODEC_LZ4:
      return LZ4_compress_fast(input, output, len, cap, 10 - ctx->clevel);
    case BLOSC2_SECOND_CODEC_LZ4HC:
      return LZ4_compress_HC(input, output, len, cap, ctx->clevel);
#if defined(HAVE_ZLIB)
    case BLOSC2_SECOND_CODEC_ZLIB:
      return zlib_wrap_compress(input, len, output, cap, ctx->clevel);
#endif
#if defined(HAVE_ZSTD)
    case BLOSC2_SECOND_CODEC_ZSTD: {
      size_t written = ZSTD_compress(output, cap, input, len, zstd_level(ctx->clevel));
      return ZSTD_isError(written) ? 0 : (int)written;
    }
#endif
    default:
      return BLOSC2_ERROR_CODEC_SUPPORT;
  }
}


/* Shuffle & compress a single block */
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
  int last_filter_index = last_filter(context, 'c');
  bool memcpyed = context->header_flags & (uint8_t)BLOSC_MEMCPYED;
  bool instr_codec = context->blosc2_flags & BLOSC2_INSTR_CODEC;
  blosc_timestamp_t last, current;
  float filter_time = 0.f;

  bool wrap_active = context->compcode2 != 0;
  if (wrap_active && (instr_codec || context->use_dict)) {
    /* Wrapped dispatch does not combine with instrumented codecs or dictionaries. */
    return BLOSC2_ERROR_CODEC_PARAM;
  }
  uint8_t* block_dest = dest;          /* block's final location (used by the wrapper's phase 2) */
  int32_t block_space = destsize - ntbytes;  /* room left for this block there */

  if (instr_codec) {
    blosc_set_timestamp(&last);
  }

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
      blosclz_state* state = blosclz_get_state(thread_context);
      const uint8_t* stream = _src + j * neblock;
      cbytes = state ? blosclz_compress_state(context->clevel, stream, neblock, dest, maxout, state) :
                       blosclz_compress(context->clevel, stream, neblock, dest, maxout, context);
    }
    else if (context->compcode == BLOSC_LZ4) {
      cbytes = lz4_wrap_compress((char*)_src + j * neblock, (size_t)neblock,
                                 (char*)dest, (size_t)maxout, accel,
                                 thread_context);
    }
    else if (context->compcode == BLOSC_BLIZZ) {
      cbytes = blizz_compress(thread_context, _src, neblock, dest, maxout, tmp, tmp2);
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
          if (load_acquire_ptr(&g_codecs[i].encoder) == NULL &&
              load_acquire_ptr(&g_codecs[i].encoder2) == NULL) {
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
            params.aad = NULL;
            params.aad_len = 0;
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

  if (wrap_active && context->second_codec == BLOSC2_SECOND_CODEC_NONE) {
    /* Feed the block's inner bytes through the outer codec.  For VL blocks the stream size
       header stays cleartext (hdr) and only the cdata is enveloped, handed to the codec as
       AAD.  The outer output may exceed the inner size, so it lands in scratch first. */
    int32_t hdr = vlblocks ? (int32_t)sizeof(int32_t) : 0;
    int32_t scratch_cap = scratch_ebsize(context, bsize);
    int32_t outer_len = block_space < scratch_cap ? block_space : scratch_cap;
    outer_len -= hdr;
    if (outer_len <= 0) {
      /* No room for the wrapped block; never fall back to storing the inner bytes. */
      return BLOSC2_ERROR_CODEC_EXPANSION;
    }
    int32_t outer_cbytes = blosc2_wrap_encode(context, block_dest + hdr, ctbytes - hdr, tmp,
                                               outer_len, hdr ? block_dest : NULL, hdr, nblock);
    if (outer_cbytes == 0) {
      /* The outer codec could not produce its output in the room given; a raw fallback would leak the inner block. */
      return BLOSC2_ERROR_CODEC_EXPANSION;
    }
    if (outer_cbytes < 0) {
      return outer_cbytes;
    }
    memcpy(block_dest + hdr, tmp, (unsigned int)outer_cbytes);
    return hdr + outer_cbytes;
  }

  if (context->secondary_blocks != NULL) {
    /* Each block has a private slot: secondary size, primary size, payload.
     * The last two fields can be copied directly to the selected chunk. */
    uint8_t* slot = context->secondary_blocks + nblock * context->secondary_stride;
    int32_t cap = (int32_t)(context->secondary_stride - 8);
    int n = compress_secondary_block(context, (const char*)block_dest, ctbytes,
                                     (char*)slot + 8, cap);
    if (n < 0) return n;
    _sw32(slot, n);
    _sw32(slot + 4, ctbytes);
  }
  return ctbytes;
}


static void delta_dref_sync(blosc2_context* context, blosc2_pthread_mutex_t** delta_mutex,
                            blosc2_pthread_cond_t** delta_cv, int** dref_not_init) {
  struct blosc_job_group* job = context->job;
  *delta_mutex = job != NULL ? &job->delta_mutex : &context->delta_mutex;
  *delta_cv = job != NULL ? &job->delta_cv : &context->delta_cv;
  *dref_not_init = job != NULL ? &job->dref_not_init : &context->dref_not_init;
}


static void delta_wait_dref(blosc2_context* context) {
  blosc2_pthread_mutex_t* delta_mutex;
  blosc2_pthread_cond_t* delta_cv;
  int* dref_not_init;

  delta_dref_sync(context, &delta_mutex, &delta_cv, &dref_not_init);
  blosc2_pthread_mutex_lock(delta_mutex);
  while (*dref_not_init) {
    blosc2_pthread_cond_wait(delta_cv, delta_mutex);
  }
  blosc2_pthread_mutex_unlock(delta_mutex);
}


static void delta_release_dref(blosc2_context* context) {
  blosc2_pthread_mutex_t* delta_mutex;
  blosc2_pthread_cond_t* delta_cv;
  int* dref_not_init;

  delta_dref_sync(context, &delta_mutex, &delta_cv, &dref_not_init);
  blosc2_pthread_mutex_lock(delta_mutex);
  if (*dref_not_init) {
    *dref_not_init = 0;
    blosc2_pthread_cond_broadcast(delta_cv);
  }
  blosc2_pthread_mutex_unlock(delta_mutex);
}


/* Process the filter pipeline (decompression mode) */
int pipeline_backward(struct thread_context* thread_context, const int32_t bsize, uint8_t* dest,
                      const int32_t offset, uint8_t* src, uint8_t* tmp,
                      uint8_t* tmp2, int last_filter_index, int32_t nblock) {
  (void)tmp2;
  blosc2_context* context = thread_context->parent_context;
  int32_t typesize = context->typesize;
  uint8_t* filters = context->filters;
  uint8_t* filters_meta = context->filters_meta;
  uint8_t* _src = (next_filter(context, BLOSC2_MAX_FILTERS, 'd') == BLOSC_DELTA &&
                   context->postfilter == NULL) ? (dest + offset) : src;
  uint8_t* _dest = tmp;
  int errcode = 0;

  for (int i = BLOSC2_MAX_FILTERS - 1; i >= 0; i--) {
    if (do_nothing(context, i, 'd')) {
      continue;
    }
    int first_index = i;
#ifdef BLOSC_USE_FUSED_SHUFFLE_BYTEDELTA
    int fused_size = fused_shuffle_bytedelta_size(context, i - 1);
    if (fused_size) {
      first_index = i - 1;
    }
#endif
    // Delta filter requires the whole chunk ready. A fused inverse ends at
    // SHUFFLE's position, so select its sink using the pair's first index.
    int last_copy_filter = (last_filter_index == first_index) || (filters[i] == BLOSC_DELTA) ||
                           (next_filter(context, first_index, 'd') == BLOSC_DELTA);
    if (last_copy_filter && context->postfilter == NULL &&
        (filters[i] == BLOSC_DELTA || _src != dest + offset)) {
      _dest = dest + offset;
    } else {
      _dest = (_src == src) ? tmp : src;
    }
    int rc = BLOSC2_ERROR_SUCCESS;
#ifdef BLOSC_USE_FUSED_SHUFFLE_BYTEDELTA
    if (fused_size && shuffle_bytedelta_backward(_src, _dest, bsize, fused_size)) {
      i--;
      _src = _dest;
      if (last_filter_index == i) {
        break;
      }
      continue;
    }
#endif
    if (filters[i] <= BLOSC2_DEFINED_FILTERS_STOP) {
      switch (filters[i]) {
        case BLOSC_SHUFFLE:
          blosc2_unshuffle(shuffle_size(context, i), bsize, _src, _dest);
          break;
        case BLOSC_BITSHUFFLE:
          if (bitunshuffle(typesize, bsize, _src, _dest, bitshuffle_scratch(thread_context, bsize),
                           context->src[BLOSC2_CHUNK_VERSION]) < 0) {
            return BLOSC2_ERROR_FILTER_PIPELINE;
          }
          break;
        case BLOSC_DELTA:
          if (_src != _dest) {
            memcpy(_dest, _src, (size_t)bsize);
          }
          if (offset != 0 && !thread_context->serial) {
            delta_wait_dref(context);
          }
          delta_decoder(offset == 0 ? _dest : dest, offset, bsize, typesize, _dest);
          break;
        default:
          BLOSC_TRACE_ERROR("Filter %d not handled during decompression.", filters[i]);
          errcode = -1;
      }
    } else {
        // Look for the filters_meta in user filters and run it
        for (uint64_t j = 0; j < g_nfilters; ++j) {
          if (g_filters[j].id == filters[i]) {
            if (load_acquire_ptr(&g_filters[j].backward) == NULL) {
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

    // do_nothing() skipped the filters that leave the block as it is (TRUNC_PREC is not undone);
    // the output of this filter is the input of the next one
    _src = _dest;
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
      int64_t val8;
      memcpy(&val8, src + BLOSC_EXTENDED_HEADER_LENGTH, sizeof(val8));
      int64_t* dest8 = (int64_t*)dest;
      for (int i = 0; i < nitems; i++) {
        dest8[i] = val8;
      }
      break;
    }
    case 4: {
      int32_t val4;
      memcpy(&val4, src + BLOSC_EXTENDED_HEADER_LENGTH, sizeof(val4));
      int32_t* dest4 = (int32_t*)dest;
      for (int i = 0; i < nitems; i++) {
        dest4[i] = val4;
      }
      break;
    }
    case 2: {
      int16_t val2;
      memcpy(&val2, src + BLOSC_EXTENDED_HEADER_LENGTH, sizeof(val2));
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


/* The existing VL size prefix is AAD. Append an active secondary selector
 * so changing or clearing it fails authentication, retaining the old encoding for zero. */
static int block_aad(uint8_t aad[5], const uint8_t* prefix, int hdr, uint8_t secondary) {
  if (hdr) memcpy(aad, prefix, (size_t)hdr);
  if (secondary) aad[hdr++] = secondary;
  return hdr;
}

/* Decompress & unshuffle a single block */
static int blosc_d(
    struct thread_context* thread_context, int32_t bsize,
    int32_t leftoverblock, bool memcpyed, const uint8_t* src, int32_t srcsize, int32_t src_offset,
    int32_t nblock, uint8_t* dest, int32_t dest_offset, uint8_t* tmp, uint8_t* tmp2) {
  blosc2_context* context = thread_context->parent_context;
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

  /* The chunk's wrapped bit and the effective outer-codec identity must agree
     (fail closed both ways). */
  int32_t compcode2_eff = wrap_codec_effective(context);
  bool wrapped_chunk = (context->blosc2_flags2 & BLOSC2_WRAPPED) != 0;
  uint8_t secondary = context->blosc2_flags2 & BLOSC2_SECONDARY_MASK;
  if (wrapped_chunk != (compcode2_eff != 0)) {
    BLOSC_TRACE_ERROR("Wrapped-bit/codec disagreement (wrapped bit %d, outer codec %d).",
                      (int)wrapped_chunk, compcode2_eff);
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
        !blosc2_checked_mul_size((size_t)context->nblocks, sizeof(int32_t), &bstarts_nbytes) ||
        !blosc2_checked_add_size((size_t)BLOSC_EXTENDED_HEADER_LENGTH, bstarts_nbytes, &trailer_offset) ||
        !blosc2_checked_mul_size((size_t)context->nblocks, sizeof(int32_t), &block_csizes_nbytes) ||
        !blosc2_checked_add_size(sizeof(int32_t) + sizeof(int64_t), block_csizes_nbytes, &trailer_meta_nbytes) ||
        !blosc2_checked_add_size(trailer_offset, trailer_meta_nbytes, &lazy_trailer_end) ||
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
    int32_t max_lazy_block_csize = scratch_ebsize(context, context->blocksize);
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
      if (!blosc2_checked_add_i64(frame->file_offset, chunk_offset, &io_pos)) {
        frame_reader_release(frame, io_cb, fp);
        BLOSC_TRACE_ERROR("Lazy chunk offset overflows file position.");
        return BLOSC2_ERROR_INVALID_HEADER;
      }
      if (!blosc2_checked_add_i64(io_pos, src_offset, &io_pos)) {
        frame_reader_release(frame, io_cb, fp);
        BLOSC_TRACE_ERROR("Lazy block offset overflows file position.");
        return BLOSC2_ERROR_INVALID_HEADER;
      }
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

  if (wrapped_chunk || secondary) {
    /* Undo the outer stages before parsing any primary stream headers. */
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
    /* In VL-block chunks the cleartext size field precedes the ciphertext and
       is fed to the outer codec as associated data (see blosc_c). */
    int32_t hdr = vlblocks ? (int32_t)sizeof(int32_t) : 0;
    if (bspan <= hdr || bspan > srcsize) {
      return BLOSC2_ERROR_DATA;
    }
    const uint8_t* prefix = src;
    src += hdr;
    srcsize = bspan - hdr;
    if (wrapped_chunk) {
      uint8_t aad[5];
      int aad_len = block_aad(aad, prefix, hdr, secondary);
      int32_t cap = scratch_ebsize(context, bsize);
      uint8_t* decrypted = secondary ? tmp : tmp2;
      int n = blosc2_wrap_decode(context, src, srcsize, decrypted, cap, aad_len ? aad : NULL, aad_len, nblock);
      if (n < 0) return n;
      if (!n || n > cap) return BLOSC2_ERROR_CODEC_EXPANSION;
      src = decrypted;
      srcsize = n;
    }
    if (secondary) {
      if (srcsize <= 4) return BLOSC2_ERROR_DATA;
      int32_t len = sw32_(src);
      int streams = (dont_split || leftoverblock) ? 1 : typesize;
      if (len <= 0 || (int64_t)len > (int64_t)bsize + (vlblocks ? 0 : 4 * streams)) return BLOSC2_ERROR_DATA;
      src += sizeof(int32_t);
      srcsize -= sizeof(int32_t);
      if ((secondary == BLOSC2_SECONDARY_ZLIB || secondary == BLOSC2_SECONDARY_ZSTD) &&
          srcsize > secondary_bound(secondary, len)) return BLOSC2_ERROR_DATA;
      int n;
      switch (secondary) {
        case BLOSC2_SECONDARY_BLOSCLZ:
          n = blosclz_decompress(src, srcsize, tmp2, len);
          break;
        case BLOSC2_SECONDARY_LZ4:
          n = LZ4_decompress_safe((const char*)src, (char*)tmp2, srcsize, len);
          break;
#if defined(HAVE_ZLIB)
        case BLOSC2_SECONDARY_ZLIB:
          n = zlib_wrap_decompress((const char*)src, srcsize, (char*)tmp2, len);
          break;
#endif
#if defined(HAVE_ZSTD)
        case BLOSC2_SECONDARY_ZSTD:
          n = zstd_wrap_decompress(thread_context, (const char*)src, srcsize, (char*)tmp2, len, false);
          break;
#endif
        default:
          return BLOSC2_ERROR_CODEC_SUPPORT;
      }
      if (n != len) return BLOSC2_ERROR_DATA;
      src = tmp2;
      srcsize = n;
    }
  }

  int last_filter_index = last_filter(context, 'd');
  if (compformat == BLOSC_BLIZZ_FORMAT &&
      (last_filter_index >= 0 || context->compcode_meta != 0 || !dont_split)) {
    return BLOSC2_ERROR_CODEC_PARAM;
  }
  if (instr_codec) {
    // If instrumented, we don't want to run the filters
    _dest = dest + dest_offset;
  }
  else if ((last_filter_index >= 0 && next_filter(context, BLOSC2_MAX_FILTERS, 'd') != BLOSC_DELTA) ||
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
  /* The splits must cover the whole block, or part of tmp is left unwritten */
  if (neblock * nstreams != bsize) {
    BLOSC_ERROR(BLOSC2_ERROR_DATA);
  }
  for (int j = 0; j < nstreams; j++) {
    if (vlblocks) {
      if (wrapped_chunk || secondary) {
        /* The cleartext size was consumed before decoding the outer stages. */
        neblock = bsize;
        cbytes = srcsize;
        srcsize = 0;
      }
      else {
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
        nbytes = zstd_wrap_decompress(thread_context, (const char*)src, (size_t)cbytes,
                                      (char*)_dest, (size_t)neblock, context->use_dict);
      }
  #endif /*  HAVE_ZSTD */
      else if (compformat == BLOSC_BLIZZ_FORMAT) {
        // With a postfilter, tmp holds its input; use the idle thread scratch buffer
        // so dest stays untouched before the postfilter runs.
        uint8_t* blizz_tmp = _dest == tmp ?
            (tmp2 == thread_context->tmp2 ? thread_context->tmp3 : thread_context->tmp2) : tmp;
        nbytes = blizz_decompress(src, cbytes, _dest, neblock, typesize, blizz_tmp, tmp2);
      }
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
              if (load_acquire_ptr(&g_codecs[i].decoder) == NULL &&
                  load_acquire_ptr(&g_codecs[i].decoder2) == NULL) {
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
                params.aad = NULL;
                params.aad_len = 0;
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

  if (secondary && srcsize != 0) return BLOSC2_ERROR_DATA;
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
  thread_context->serial = false;
  thread_context->blosclz_state = NULL;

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
    my_free(thread_context);
    return NULL;
  }
  return thread_context;
}

/* free members of thread_context, but not thread_context itself */
static void destroy_thread_context(struct thread_context* thread_context) {
  my_free(thread_context->tmp);
  free(thread_context->blosclz_state);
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
   * was still alive, or that belongs to the parent of a forked process.  The
   * epoch mismatch tells us the pool pointer is dangling or has no threads;
   * clear it so the re-attach logic below creates a fresh one. */
  if (context->thread_backend == BLOSC_BACKEND_SHARED_POOL &&
      context->pool_epoch != load_acquire_int(&g_destroy_count)) {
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

/* Scratch capacity depends on both block size and typesize: each region
   holds one block plus 4 * typesize bytes. */
static int fit_thread_context(struct thread_context* thread_context, blosc2_context* context) {
  int32_t ebsize = scratch_ebsize(context, context->blocksize);
  if ((size_t)4 * ebsize <= thread_context->tmp_nbytes) {
    return 0;
  }
  my_free(thread_context->tmp);
  thread_context->tmp = my_malloc((size_t)4 * ebsize);
  if (thread_context->tmp == NULL) {
    thread_context->tmp_nbytes = 0;
    thread_context->tmp_blocksize = 0;
    return BLOSC2_ERROR_MEMORY_ALLOC;
  }
  thread_context->tmp_nbytes = (size_t)4 * ebsize;
  thread_context->tmp2 = thread_context->tmp + ebsize;
  thread_context->tmp3 = thread_context->tmp2 + ebsize;
  thread_context->tmp4 = thread_context->tmp3 + ebsize;
  thread_context->tmp_blocksize = context->blocksize;
  return 0;
}

/* Defined next to the per-thread tmp cache below */
static struct thread_context* serial_context_take_tls(blosc2_context* context);
static void serial_context_put(struct thread_context* thread_context);

/* The thread_context for serial work (serial jobs, getitem, single blocks),
   sized for `context`; give it back with serial_context_put().  This is the
   calling OS thread's one, unless that is in use (a serial job started from a
   prefilter, postfilter or codec of another one), it would grow too large for
   keeping it per thread, or the platform has no per-thread cache.  Then it is
   the context's own one, handled as before the per-thread one existed: rebuilt
   when the block size changes, kept until the context is freed, and used for
   all serial work of that context from then on. */
static struct thread_context* serial_context_get(blosc2_context* context) {
  struct thread_context* thread_context = NULL;
  if (context->serial_context == NULL) {
    thread_context = serial_context_take_tls(context);
  }
  if (thread_context == NULL) {
    if (context->serial_context != NULL &&
        context->serial_context->tmp_blocksize != context->blocksize) {
      free_thread_context(context->serial_context);
      context->serial_context = NULL;
    }
    if (context->serial_context == NULL) {
      context->serial_context = create_thread_context(context, 0);
      if (context->serial_context == NULL) {
        return NULL;
      }
    }
    else if (fit_thread_context(context->serial_context, context) < 0) {
      return NULL;
    }
    thread_context = context->serial_context;
  }
  thread_context->parent_context = context;
  thread_context->tid = 0;
  thread_context->serial = true;
  return thread_context;
}

static int run_serial_job(blosc2_context* context) {
  struct thread_context* thread_context = serial_context_get(context);
  if (thread_context == NULL) {
    return BLOSC2_ERROR_THREAD_CREATE;
  }
  int ntbytes = serial_blosc(thread_context);
  serial_context_put(thread_context);
  return ntbytes;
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
    ntbytes = run_serial_job(context);
  }
  else {
    rc = check_nthreads(context, true);
    if (rc < 0) {
      /* Backend startup failed; run serially and retry on the next parallel job. */
      ntbytes = run_serial_job(context);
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

  /* The block size and the filters divide by the typesize */
  if (typesize <= 0) {
    BLOSC_TRACE_ERROR("The typesize must be positive, not %d.", typesize);
    return BLOSC2_ERROR_INVALID_PARAM;
  }

  /* Check typesize limits */
  if (typesize > BLOSC2_MAXTYPESIZE) {
    // If typesize is too large for Blosc2, return an error
    BLOSC_TRACE_ERROR("Typesize cannot exceed %d bytes.", BLOSC2_MAXTYPESIZE);
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  /* Now, cap typesize so that blosc2 split machinery can continue to work.  This has to be
     done before the tuner chooses the block size, which depends on the typesize: a buffer
     with a larger typesize is a plain stream of bytes and is blocked as one. */
  if (typesize > BLOSC_MAX_TYPESIZE) {
    /* If typesize is too large, treat buffer as an 1-byte stream. */
    typesize = 1;
  }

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
       the outer codec of a wrapped chunk (compcode2). */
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
  context->blosc2_flags2 = 0;
  if (context->compcode2 != 0) {
    context->blosc2_flags2 |= BLOSC2_WRAPPED;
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
          if (load_acquire_ptr(&g_tuners[i].init) == NULL) {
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
          if (load_acquire_ptr(&g_tuners[i].init) == NULL) {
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
  /* The header must record the block size that the tuner settled on (it rounds a requested
     one to a multiple of the typesize, for instance), not the one that was asked for: a reader
     splits the chunk into blocks of the size in the header.  Variable-length block chunks
     store something else there and set it themselves. */
  context->header_blocksize = context->blocksize;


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

  if (context->compcode == BLOSC_BLIZZ &&
      (context->compcode_meta != 0 || (context->prefilter && !prefilter_writes_source(context, src)) ||
       last_filter(context, 'c') >= 0 || context->splitmode == BLOSC_ALWAYS_SPLIT)) {
    BLOSC_TRACE_ERROR("Blizz requires zero metadata, no outer filters and unsplit blocks.");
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
  int32_t chunk_cbytes;
  if (context->src == NULL || context->srcsize < BLOSC_EXTENDED_HEADER_LENGTH ||
      offset < 0 || nbytes < 0 || context->nblocks <= 0 ||
      blosc2_cbuffer_sizes(context->src, NULL, &chunk_cbytes, NULL) < 0 ||
      offset > chunk_cbytes || nbytes > chunk_cbytes - offset) {
    return BLOSC2_ERROR_INVALID_HEADER;
  }
  int64_t trailer_end = BLOSC_EXTENDED_HEADER_LENGTH +
      (int64_t)context->nblocks * sizeof(int32_t) + sizeof(int32_t) + sizeof(int64_t);
  if (trailer_end > context->srcsize) return BLOSC2_ERROR_READ_BUFFER;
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
  if (nchunk_lazy < 0 || chunk_offset < 0 || frame->file_offset < 0 ||
      (!frame->sframe && (chunk_offset < FRAME_HEADER_MINLEN ||
       chunk_offset > frame->len || chunk_cbytes > frame->len - chunk_offset))) {
    return BLOSC2_ERROR_INVALID_HEADER;
  }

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
    if (!blosc2_checked_add_i64(frame->file_offset, chunk_offset, &io_pos)) {
      BLOSC_TRACE_ERROR("Lazy chunk offset overflows file position.");
      if (fp != NULL) {
        frame_reader_release(frame, io_cb, fp);
      }
      return BLOSC2_ERROR_INVALID_HEADER;
    }
    if (!blosc2_checked_add_i64(io_pos, offset, &io_pos)) {
      BLOSC_TRACE_ERROR("Lazy block offset overflows file position.");
      if (fp != NULL) {
        frame_reader_release(frame, io_cb, fp);
      }
      return BLOSC2_ERROR_INVALID_HEADER;
    }
  }
  if (fp == NULL) {
    BLOSC_TRACE_ERROR("%s", open_error);
    return BLOSC2_ERROR_FILE_OPEN;
  }
  if (!blosc2_checked_add_i64(io_pos, nbytes, NULL)) {
    frame_reader_release(frame, io_cb, fp);
    return BLOSC2_ERROR_INVALID_HEADER;
  }

  uint8_t* read_buffer = buffer;
  int64_t rbytes = io_cb->read((void**)&read_buffer, 1, nbytes, io_pos, fp);
  bool complete = rbytes == nbytes && read_buffer != NULL;
  if (complete && read_buffer != buffer) {
    // An io that hands out its own memory (mmap) keeps owning it
    memcpy(buffer, read_buffer, (size_t)nbytes);
  }
  frame_reader_release(frame, io_cb, fp);
  if (!complete) {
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

  if (context->block_maskout != NULL) {
    if (context->block_maskout_nitems != context->nblocks) {
      BLOSC_TRACE_ERROR("The number of items in block_maskout (%d) must match the number"
                        " of blocks in chunk (%d).",
                        context->block_maskout_nitems, context->nblocks);
      return BLOSC2_ERROR_DATA;
    }
    if (filters_contain(context->filters, BLOSC_DELTA)) {
      bool any_needed = false;
      for (int i = 0; i < context->block_maskout_nitems; ++i) {
        if (!context->block_maskout[i]) {
          any_needed = true;
          break;
        }
      }
      if (any_needed) {
        // Delta filter encodes subsequent blocks relative to block 0; block 0 must be unmasked.
        context->block_maskout[0] = false;
      }
    }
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
        !blosc2_checked_mul_size((size_t)context->nblocks, sizeof(int32_t), &bstarts_nbytes) ||
        !blosc2_checked_add_size((size_t)context->header_overhead, bstarts_nbytes, &bstarts_end_tmp) ||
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
    if (context->schunk == NULL || context->schunk->frame == NULL) {
      BLOSC_TRACE_ERROR("Lazy VL block needs an associated super-chunk with a frame.");
      return BLOSC2_ERROR_INVALID_PARAM;
    }
    size_t block_csizes_nbytes;
    size_t trailer_meta_nbytes;
    size_t lazy_trailer_end;
    if (context->srcsize < 0 || context->nblocks < 0 ||
        !blosc2_checked_mul_size((size_t)context->nblocks, sizeof(int32_t), &block_csizes_nbytes) ||
        !blosc2_checked_add_size(sizeof(int32_t) + sizeof(int64_t), block_csizes_nbytes, &trailer_meta_nbytes) ||
        !blosc2_checked_add_size((size_t)bstarts_end, trailer_meta_nbytes, &lazy_trailer_end) ||
        (size_t)context->srcsize < lazy_trailer_end) {
      BLOSC_TRACE_ERROR("Lazy trailer exceeds source buffer.");
      return BLOSC2_ERROR_READ_BUFFER;
    }
  }
  srcsize -= bstarts_end;

  /* Read optional dictionary if flag set.  A memcpyed chunk has none, even if the flag says so
     (older versions left it on chunks with a dictionary that did not compress) */
  if ((context->blosc2_flags & BLOSC2_USEDICT) && !memcpyed && !is_lazy) {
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
  else if ((context->blosc2_flags & BLOSC2_USEDICT) && !memcpyed && is_lazy) {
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
      // Bound the on-disk spans before using them to size worker buffers.
      int32_t max_plain = context->sourcesize < BLOSC2_MAXBLOCKSIZE ? context->sourcesize : BLOSC2_MAXBLOCKSIZE;
      if (max_plain <= 0 || max_csize > scratch_ebsize(context, max_plain)) {
        BLOSC_TRACE_ERROR("Lazy VL block exceeds the maximum encoded size.");
        return BLOSC2_ERROR_INVALID_HEADER;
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
    /* A memcpy'ed chunk stores plaintext without ever going through the outer codec; refuse. */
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
    if (vlblocks) {
      return BLOSC2_ERROR_WRITE_BUFFER;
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


static int compress_primary(blosc2_context* context) {
  int ntbytes = 0;
  blosc_timestamp_t last = {0}, current;
  bool memcpyed = context->header_flags & (uint8_t)BLOSC_MEMCPYED;

  if (context->tuner_params != NULL) {
    blosc_set_timestamp(&last);
  }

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
      if (context->dict_cdict != NULL) {
        // The copy overwrote the dictionary that this pass was going to use
        context->dest[BLOSC2_CHUNK_BLOSC2_FLAGS] &= ~(uint8_t)BLOSC2_USEDICT;
      }
      // and clear the memcpy bit in context (for next reuse)
      context->header_flags &= ~(uint8_t)BLOSC_MEMCPYED;
    }
  }
  else {
    // Check whether we have a run for the whole chunk
    int dict_training = context->use_dict && (context->dict_cdict == NULL);
    int start_csizes = context->header_overhead + 4 * context->nblocks;
    if ((!context->compcode2 || context->second_codec == BLOSC2_SECOND_CODEC_NONE) &&
        !dict_training && ntbytes == (int)(start_csizes + nstreams * sizeof(int32_t))) {
      if (context->compcode2 != 0) {
        /* Whole-chunk zero runs would become a codec-free special value, bypassing the outer codec; refuse. */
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
          if (load_acquire_ptr(&g_tuners[i].init) == NULL) {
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


static int reorder_blocks_output(blosc2_context* context);

/* Both passes use logical block order. The primary bytes stay available until
 * every block has succeeded and the complete candidate is strictly smaller. */
static int secondary_candidate(blosc2_context* ctx, const uint8_t* src, int32_t size,
                               uint8_t* dst, int32_t capacity) {
  const uint8_t selector = (uint8_t)secondary_selector(ctx->second_codec);
  const bool vl = (ctx->blosc2_flags2 & BLOSC2_VL_BLOCKS) != 0;
  const int hdr = vl ? 4 : 0;
  const uint8_t* starts = src + BLOSC_EXTENDED_HEADER_LENGTH;
  int32_t pos = sw32_(starts);
  if (capacity <= pos) return 0;
  memcpy(dst, src, (size_t)pos);
  for (int32_t i = 0; i < ctx->nblocks; ++i) {
    int32_t start = sw32_(starts + 4 * i);
    int32_t end = i + 1 == ctx->nblocks ? size : sw32_(starts + 4 * (i + 1));
    int32_t len = end - start - hdr;
    if (len <= 0 || capacity - pos <= hdr + 4) return 0;
    _sw32(dst + BLOSC_EXTENDED_HEADER_LENGTH + 4 * i, pos);
    if (vl) memcpy(dst + pos, src + start, 4);
    pos += hdr;
    _sw32(dst + pos, len);
    pos += 4;
    int32_t cap = capacity - pos;
    int32_t bound = secondary_bound(selector, len);
    if (cap > bound) cap = bound;
    const char* input = (const char*)src + start + hdr;
    char* output = (char*)dst + pos;
    int n = compress_secondary_block(ctx, input, len, output, cap);
    if (n < 0) return n;
    if (!n) return 0;
    pos += n;
  }
  dst[BLOSC2_CHUNK_VERSION] = BLOSC2_VERSION_FORMAT_FLAGS;
  dst[BLOSC2_CHUNK_BLOSC2_FLAGS2] |= selector;
  _sw32(dst + BLOSC2_CHUNK_CBYTES, pos);
  return pos;
}

static int wrap_selected_chunk(blosc2_context* ctx, const uint8_t* src, int32_t size,
                               uint8_t* dst, int32_t capacity) {
  const uint8_t* starts = src + BLOSC_EXTENDED_HEADER_LENGTH;
  uint8_t secondary = src[BLOSC2_CHUNK_BLOSC2_FLAGS2] & BLOSC2_SECONDARY_MASK;
  int hdr = (ctx->blosc2_flags2 & BLOSC2_VL_BLOCKS) ? 4 : 0;
  int32_t pos = sw32_(starts);
  if (pos > capacity) return BLOSC2_ERROR_CODEC_EXPANSION;
  memcpy(dst, src, (size_t)pos);
  for (int32_t i = 0; i < ctx->nblocks; ++i) {
    int32_t start = sw32_(starts + 4 * i);
    int32_t end = i + 1 == ctx->nblocks ? size : sw32_(starts + 4 * (i + 1));
    if (capacity - pos <= hdr) return BLOSC2_ERROR_CODEC_EXPANSION;
    _sw32(dst + BLOSC_EXTENDED_HEADER_LENGTH + 4 * i, pos);
    if (hdr) memcpy(dst + pos, src + start, (size_t)hdr);
    pos += hdr;
    uint8_t aad[5];
    int aad_len = block_aad(aad, src + start, hdr, secondary);
    int n = blosc2_wrap_encode(ctx, src + start + hdr, end - start - hdr, dst + pos, capacity - pos,
                               aad_len ? aad : NULL, aad_len, i);
    if (n < 0) return n;
    if (!n || n > capacity - pos) return BLOSC2_ERROR_CODEC_EXPANSION;
    pos += n;
  }
  _sw32(dst + BLOSC2_CHUNK_CBYTES, pos);
  return pos;
}

/* Primary blocks finish out of order. Use their saved lengths to gather just
 * the winning representation in logical order, without reordering the input. */
static int gather_secondary_blocks(blosc2_context* ctx, uint8_t* dest, int32_t start,
                                   int32_t limit, bool keep_primary) {
  int64_t total = start;
  bool selected = true;
  for (int32_t i = 0; i < ctx->nblocks; ++i) {
    int32_t n = sw32_(ctx->secondary_blocks + i * ctx->secondary_stride);
    total += 4 + n;
    if (!n || total > limit) {
      selected = false;
      break;
    }
  }
  if (!selected && !keep_primary) return 0;

  memcpy(dest, ctx->dest, (size_t)start);
  int32_t pos = start;
  for (int32_t i = 0; i < ctx->nblocks; ++i) {
    const uint8_t* slot = ctx->secondary_blocks + i * ctx->secondary_stride;
    const uint8_t* src = selected ? slot + 4 : ctx->dest + sw32_(ctx->bstarts + i);
    int32_t len = selected ? 4 + sw32_(slot) : sw32_(slot + 4);
    _sw32(dest + BLOSC_EXTENDED_HEADER_LENGTH + 4 * i, pos);
    memcpy(dest + pos, src, (size_t)len);
    pos += len;
  }
  if (selected) {
    dest[BLOSC2_CHUNK_VERSION] = BLOSC2_VERSION_FORMAT_FLAGS;
    dest[BLOSC2_CHUNK_BLOSC2_FLAGS2] |= (uint8_t)secondary_selector(ctx->second_codec);
    _sw32(dest + BLOSC2_CHUNK_CBYTES, pos);
  }
  return pos;
}

static int blosc_compress_context(blosc2_context* ctx) {
  if (ctx->second_codec == BLOSC2_SECOND_CODEC_NONE || (ctx->header_flags & BLOSC_MEMCPYED) ||
      (ctx->use_dict && !ctx->dict_cdict) || (ctx->blosc2_flags & BLOSC2_INSTR_CODEC)) {
    return compress_primary(ctx);
  }

  int32_t cap = ctx->destsize;
  bool vl = (ctx->blosc2_flags2 & BLOSC2_VL_BLOCKS) != 0;
  bool raw_fallback = !vl && !ctx->compcode2 && !ctx->prefilter;
  /* The primary representation can exceed the caller's capacity even when
   * the chained result fits. Allow for raw primary streams and their lengths. */
  int splits = (ctx->header_flags & 0x10) ? 1 : ctx->typesize;
  int64_t bound = (int64_t)ctx->output_bytes + ctx->sourcesize + 4LL * ctx->nblocks * splits;
  int32_t primary_cap = bound > INT32_MAX ? INT32_MAX : (int32_t)bound;
  if (ctx->prefilter && !ctx->compcode2 && !vl && cap >= ctx->sourcesize + BLOSC_EXTENDED_HEADER_LENGTH) {
    primary_cap = cap;  /* preserve the primary encoder's prefiltered memcpy fallback */
  }
  if (ctx->output_bytes > primary_cap || ctx->output_bytes > cap) return BLOSC2_ERROR_WRITE_BUFFER;
  uint8_t* dest = ctx->dest;
  uint8_t* primary = malloc((size_t)primary_cap);
  if (!primary) return BLOSC2_ERROR_MEMORY_ALLOC;
  memcpy(primary, dest, (size_t)ctx->output_bytes);
  ctx->destsize = primary_cap;
  ctx->dest = primary;
  ctx->bstarts = (int32_t*)(primary + BLOSC_EXTENDED_HEADER_LENGTH);
  int32_t start = ctx->output_bytes;
  /* Try the fast secondary codecs while each primary block is still hot.
   * If scratch is unavailable, the serial second pass remains valid. */
  if (!vl && !ctx->compcode2 && ctx->new_nthreads > 1 && ctx->sourcesize / ctx->blocksize > 1 &&
      (ctx->second_codec == BLOSC2_SECOND_CODEC_BLOSCLZ || ctx->second_codec == BLOSC2_SECOND_CODEC_LZ4)) {
    int32_t maxlen = ctx->blocksize + 4 * splits;
    int32_t max_payload = ctx->second_codec == BLOSC2_SECOND_CODEC_BLOSCLZ ? maxlen : LZ4_compressBound(maxlen);
    /* Two size fields per slot, aligned even for odd block sizes. */
    ctx->secondary_stride = ((size_t)max_payload + 8 + 3) & ~(size_t)3;
    size_t bytes;
    if (max_payload > 0 && blosc2_checked_mul_size(ctx->secondary_stride, (size_t)ctx->nblocks, &bytes)) {
      ctx->secondary_blocks = malloc(bytes);
    }
  }
  int size = compress_primary(ctx);
  uint8_t* candidate = NULL;
  if (size <= 0) goto done;
  if ((primary[BLOSC2_CHUNK_FLAGS] & BLOSC_MEMCPYED) ||
      ((primary[BLOSC2_CHUNK_BLOSC2_FLAGS] >> 4) & BLOSC2_SPECIAL_MASK)) {
    if (ctx->compcode2) { size = BLOSC2_ERROR_CODEC_EXPANSION; goto done; }
    if (size > cap) { size = 0; goto done; }
    memcpy(dest, primary, (size_t)size);
    goto done;
  }

  int32_t limit = size - 1;
  int32_t raw_size = ctx->sourcesize + BLOSC_EXTENDED_HEADER_LENGTH;
  if (raw_fallback && raw_size < size) limit = raw_size - 1;
  if (limit > cap) limit = cap;
  int n;
  if (ctx->secondary_blocks != NULL) {
    bool keep_primary = size <= cap && !(raw_fallback && raw_size < size);
    n = gather_secondary_blocks(ctx, dest, start, limit, keep_primary);
  } else {
    ctx->output_bytes = size;
    int rc = reorder_blocks_output(ctx);
    if (rc < 0) { size = rc; goto done; }
    candidate = ctx->compcode2 ? malloc((size_t)size) : dest;
    if (!candidate) { size = BLOSC2_ERROR_MEMORY_ALLOC; goto done; }
    n = secondary_candidate(ctx, primary, size, candidate, limit);
  }
  if (n < 0) { size = n; goto done; }
  /* Encryption is performed once, after selection, even on fallback. */
  if (ctx->compcode2) {
    size = wrap_selected_chunk(ctx, n ? candidate : primary, n ? n : size, dest, cap);
  } else if (n) {
    size = n;
  } else if (raw_fallback && raw_size < size && raw_size <= cap) {
    memcpy(dest, primary, BLOSC_EXTENDED_HEADER_LENGTH);
    dest[BLOSC2_CHUNK_FLAGS] |= BLOSC_MEMCPYED;
    dest[BLOSC2_CHUNK_BLOSC2_FLAGS] &= (uint8_t)~BLOSC2_USEDICT;
    _sw32(dest + BLOSC2_CHUNK_CBYTES, raw_size);
    memcpy(dest + BLOSC_EXTENDED_HEADER_LENGTH, ctx->src, (size_t)ctx->sourcesize);
    size = raw_size;
  } else if (size <= cap) {
    memcpy(dest, primary, (size_t)size);
  } else {
    size = 0;
  }
done:
  free(ctx->secondary_blocks);
  ctx->secondary_blocks = NULL;
  if (candidate != dest) free(candidate);
  free(primary);
  ctx->dest = dest;
  ctx->bstarts = (int32_t*)(dest + BLOSC_EXTENDED_HEADER_LENGTH);
  ctx->destsize = ctx->output_bytes = size > 0 ? size : 0;
  return size;
}

static int blosc_compress_context_without_dict(blosc2_context* context) {
  int saved_use_dict = context->use_dict;
  context->use_dict = 0;
  context->dest[BLOSC2_CHUNK_BLOSC2_FLAGS] &= ~(uint8_t)BLOSC2_USEDICT;
  int cbytes = blosc_compress_context(context);
  context->use_dict = saved_use_dict;
  return cbytes;
}


int blosc2_ctx_set_blosc1_format(blosc2_context* context, bool enable) {
  if (context == NULL || context->do_compress != 1) {
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  context->blosc1_format = enable;
  return BLOSC2_ERROR_SUCCESS;
}


bool blosc2_ctx_get_blosc1_format(const blosc2_context* context) {
  return context != NULL && context->blosc1_format;
}


/* Check that a context set to write Blosc1 chunks only uses what the format can express */
static int blosc1_format_check(const blosc2_context* context) {
  if (!context->blosc1_format) {
    return BLOSC2_ERROR_SUCCESS;
  }
  switch (context->compcode) {
    case BLOSC_BLOSCLZ:
    case BLOSC_LZ4:
    case BLOSC_LZ4HC:
    case BLOSC_ZLIB:
    case BLOSC_ZSTD:
      break;
    default:
      BLOSC_TRACE_ERROR("Codec %d cannot be used when writing Blosc1 chunks.", context->compcode);
      return BLOSC2_ERROR_CODEC_SUPPORT;
  }
  /* The Blosc1 header only has flags for a shuffle or a bitshuffle, so the pipeline can have
     one of those and nothing else, in any of its slots. */
  int nfilters = 0;
  for (int i = 0; i < BLOSC2_MAX_FILTERS; i++) {
    uint8_t filter = context->filters[i];
    if (filter == BLOSC_NOFILTER) {
      continue;
    }
    bool plain_shuffle = (filter == BLOSC_SHUFFLE || filter == BLOSC_BITSHUFFLE) &&
                         context->filters_meta[i] == 0;
    if (!plain_shuffle || ++nfilters > 1) {
      BLOSC_TRACE_ERROR("Filter %d in slot %d cannot be used when writing Blosc1 chunks.", filter, i);
      return BLOSC2_ERROR_FILTER_PIPELINE;
    }
  }
  if (context->second_codec != BLOSC2_SECOND_CODEC_NONE || context->use_dict || (context->blosc2_flags2 & BLOSC2_VL_BLOCKS)) {
    BLOSC_TRACE_ERROR("Secondary compression, dictionaries and variable-length blocks require Blosc2 chunks.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  return BLOSC2_ERROR_SUCCESS;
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

  error = blosc1_format_check(context);
  if (error < 0) {
    return error;
  }

  /* Write the extended header, or the Blosc1 header if requested */
  error = write_compression_header(context, !context->blosc1_format);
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
      /* Move dict bytes; samples_buffer overlaps the dict (and its size) in dest,
         so this has to be a memmove, done before writing the size */
      context->dict_buffer = context->dest + context->output_bytes + sizeof(int32_t);
      memmove(context->dict_buffer, samples_buffer, (size_t)dict_actual_size);
      /* Write dict size */
      _sw32(context->dest + context->output_bytes, dict_actual_size);
      context->output_bytes += (int32_t)sizeof(int32_t);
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

/* Store block regions in logical order for VL chunks and the secondary pass.
 *
 * The decompressor derives each block's compressed span as
 * bstarts[i+1] - bstarts[i], which requires bstarts to be monotonically
 * increasing.  Multi-threaded compression writes blocks in finish order
 * (non-deterministic), so bstarts may be out of order.  This function
 * rearranges the compressed block data in the output buffer and fixes
 * bstarts so that block 0 comes first, block 1 second, and so on.
 */
static int reorder_blocks_output(blosc2_context *context) {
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
  block_start_entry *entries = malloc((size_t)nblocks * sizeof(block_start_entry));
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
  qsort(entries, (size_t)nblocks, sizeof(block_start_entry), cmp_block_start);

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

  context->blosc2_flags2 |= BLOSC2_VL_BLOCKS;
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
      // samples_buffer overlaps the dict (and its size) in dest: memmove before writing the size
      context->dict_buffer = context->dest + context->output_bytes + sizeof(int32_t);
      memmove(context->dict_buffer, samples_buffer, (size_t)dict_actual_size);
      _sw32(context->dest + context->output_bytes, dict_actual_size);
      context->output_bytes += (int32_t)sizeof(int32_t);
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
      // samples_buffer overlaps the dict (and its size) in dest: memmove before writing the size
      context->dict_buffer = context->dest + context->output_bytes + sizeof(int32_t);
      memmove(context->dict_buffer, samples_buffer, (size_t)dict_actual_size);
      _sw32(context->dest + context->output_bytes, dict_actual_size);
      context->output_bytes += (int32_t)sizeof(int32_t);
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

  if (cbytes == 0) return 0;

  /* Multi-threaded compression may have written blocks in non-index order.
   * Rearrange the output so that bstarts is monotonically increasing, as
   * required by the decompressor. */
  error = reorder_blocks_output(context);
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
  blosc2_init();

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
    blosc2_ctx_set_blosc1_format(cctx, getenv("BLOSC_BLOSC1_COMPAT") != NULL);
    /* Do the actual compression */
    result = blosc2_compress_ctx(cctx, src, srcsize, dest, destsize);
    /* Release context resources */
    blosc2_free_ctx(cctx);
    return result;
  }

  blosc2_pthread_mutex_lock(&global_comp_mutex);

  /* Blosc1 format is read before anything depends on it (e.g. block splitting) */
  g_global_context->blosc1_format = (getenv("BLOSC_BLOSC1_COMPAT") != NULL);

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

  error = blosc1_format_check(g_global_context);
  if (error < 0) {
    blosc2_pthread_mutex_unlock(&global_comp_mutex);
    return error;
  }

  /* Blosc1 format: chunk header without extended header */
  error = write_compression_header(g_global_context, !g_global_context->blosc1_format);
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
  ctx_clear_maskout(context);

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
      if (!blosc2_checked_add_i64(frame->file_offset, chunk_offset, &io_pos)) {
        BLOSC_TRACE_ERROR("Lazy chunk offset overflows file position.");
        frame_reader_release(frame, io_cb, fp);
        return BLOSC2_ERROR_INVALID_HEADER;
      }
      if (!blosc2_checked_add_i64(io_pos, bstart, &io_pos)) {
        BLOSC_TRACE_ERROR("Lazy block offset overflows file position.");
        frame_reader_release(frame, io_cb, fp);
        return BLOSC2_ERROR_INVALID_HEADER;
      }
    }
    if (fp == NULL) {
      BLOSC_TRACE_ERROR("Cannot open frame file for lazy VL block size peek.");
      return BLOSC2_ERROR_FILE_OPEN;
    }

    // Read only the 4-byte uncompressed-size prefix of the block span.
    uint8_t nbuf[sizeof(int32_t)];
    uint8_t* nbufp = nbuf;
    int64_t rbytes = io_cb->read((void**)&nbufp, 1, sizeof(int32_t), io_pos, fp);
    bool complete = rbytes == (int64_t)sizeof(int32_t) && nbufp != NULL;
    if (complete && nbufp != nbuf) {
      // An io that hands out its own memory (mmap) keeps owning it
      memcpy(nbuf, nbufp, sizeof(int32_t));
    }
    frame_reader_release(frame, io_cb, fp);
    if (!complete) {
      BLOSC_TRACE_ERROR("Cannot read VL-block uncompressed-size prefix from disk.");
      return BLOSC2_ERROR_FILE_READ;
    }
    int32_t neblock = sw32_(nbuf);
    if (neblock <= 0 || neblock > context->sourcesize || neblock > BLOSC2_MAXBLOCKSIZE) {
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

  struct thread_context* scontext = serial_context_get(context);
  if (scontext == NULL) {
    free(buf);
    return BLOSC2_ERROR_THREAD_CREATE;
  }

  bool memcpyed = (context->header_flags & (uint8_t)BLOSC_MEMCPYED) != 0;
  int32_t src_offset = sw32_(context->bstarts + nblock);
  int cbytes = blosc_d(scontext, bsize, 0, memcpyed,
                       context->src, context->srcsize, src_offset, nblock,
                       buf, 0, scontext->tmp, scontext->tmp2);
  serial_context_put(scontext);
  if (cbytes < 0) {
    free(buf);
    return cbytes;
  }

  *dest = buf;
  *destsize = bsize;
  return bsize;
}


/* Admission preflight: no payload, dictionary, or thread-buffer allocation.
 * Lazy sources read just the selected size prefix through the owning frame. */
int blosc2_vlblock_get_nbytes_ctx(blosc2_context* context, const void* src, int32_t srcsize,
                                int32_t nblock, int32_t* nbytes) {
  if (context == NULL || context->do_compress != 0 || src == NULL || nbytes == NULL)
    return BLOSC2_ERROR_INVALID_PARAM;
  blosc_header header;
  int rc = read_chunk_header(src, srcsize, true, &header);
  if (rc < 0) return rc;
  if (!(header.blosc2_flags2 & BLOSC2_VL_BLOCKS) ||
      (header.flags & BLOSC_MEMCPYED) || (header.blosc2_flags >> 4) != 0)
    return BLOSC2_ERROR_INVALID_PARAM;
  int32_t count = header.blocksize;
  if (nblock < 0 || nblock >= count) return BLOSC2_ERROR_INVALID_PARAM;
  int64_t table_end = BLOSC_EXTENDED_HEADER_LENGTH + (int64_t)count * sizeof(int32_t);
  bool lazy = header.blosc2_flags & 0x08u;
  int64_t required = table_end + (lazy ? sizeof(int32_t) + sizeof(int64_t) +
      (int64_t)count * sizeof(int32_t) : 0);
  if (required > srcsize || header.nbytes <= 0 || (!lazy && header.cbytes > srcsize))
    return BLOSC2_ERROR_READ_BUFFER;
  const uint8_t* bytes = src;
  int32_t start = sw32_(bytes + BLOSC_EXTENDED_HEADER_LENGTH + (int64_t)nblock * 4);
  int32_t end = nblock + 1 < count ?
      sw32_(bytes + BLOSC_EXTENDED_HEADER_LENGTH + (int64_t)(nblock + 1) * 4) : header.cbytes;
  if (start < table_end || end > header.cbytes || end <= start || end - start <= 4)
    return BLOSC2_ERROR_INVALID_HEADER;
  uint8_t prefix[4];
  if (lazy) {
    int32_t span;
    memcpy(&span, bytes + table_end + sizeof(int32_t) + sizeof(int64_t) + (int64_t)nblock * 4, 4);
    if (span != end - start) return BLOSC2_ERROR_INVALID_HEADER;
    blosc2_context probe = {0};
    probe.schunk = context->schunk;
    probe.src = src;
    probe.srcsize = srcsize;
    probe.nblocks = count;
    rc = read_lazy_chunk_bytes(&probe, start, prefix, 4,
        "Cannot open frame for VL size query.", "Cannot read VL size prefix.");
    if (rc < 0) return rc;
  }
  else {
    memcpy(prefix, bytes + start, 4);
  }
  int32_t size = sw32_(prefix);
  if (size <= 0 || size > header.nbytes || size > BLOSC2_MAXBLOCKSIZE)
    return BLOSC2_ERROR_INVALID_HEADER;
  *nbytes = size;
  return 0;
}

int blosc2_vldecompress_block_into_ctx(blosc2_context* context, const void* src, int32_t srcsize,
                                     int32_t nblock, void* dest, int32_t destsize) {
  if (dest == NULL || destsize < 0) return BLOSC2_ERROR_INVALID_PARAM;
  int32_t size;
  int rc = blosc2_vlblock_get_nbytes_ctx(context, src, srcsize, nblock, &size);
  if (rc < 0) return rc;
  if (size > destsize) return BLOSC2_ERROR_WRITE_BUFFER;
  blosc_header header;
  rc = read_chunk_header(src, srcsize, true, &header);
  if (rc < 0) return rc;
  rc = initialize_context_decompression(context, &header, src, srcsize, NULL, header.nbytes);
  if (rc < 0) return rc;
  if (context->use_dict && sw32_(context->bstarts + nblock) <
      BLOSC_EXTENDED_HEADER_LENGTH + (int64_t)context->nblocks * 4 + 4 + context->dict_size)
    return BLOSC2_ERROR_INVALID_HEADER;
  /* Never size scratch from a different block (or max compressed lazy span). */
  context->blocksize = size;
  context->blocknbytes[nblock] = size;
  struct thread_context* scontext = serial_context_get(context);
  if (scontext == NULL) return BLOSC2_ERROR_MEMORY_ALLOC;
  rc = blosc_d(scontext, size, 0, false, context->src, context->srcsize,
               sw32_(context->bstarts + nblock), nblock, dest, 0,
               scontext->tmp, scontext->tmp2);
  serial_context_put(scontext);
  if (rc < 0) return rc;
  return rc == size ? rc : BLOSC2_ERROR_DATA;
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
  blosc2_init();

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
  int32_t bsize, bsize2, leftoverblock;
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

  if (filters_contain(context->filters, BLOSC_DELTA)) {
    uint8_t* full_chunk = malloc((size_t)header->nbytes);
    if (full_chunk == NULL) {
      return BLOSC2_ERROR_MEMORY_ALLOC;
    }
    int dbytes = blosc2_decompress_ctx(context, src, srcsize, full_chunk, header->nbytes);
    context->dest = NULL;
    context->destsize = 0;
    if (dbytes < 0 || dbytes != header->nbytes) {
      free(full_chunk);
      return dbytes < 0 ? dbytes : BLOSC2_ERROR_DATA;
    }
    memcpy(dest, full_chunk + start_bytes64, (size_t)nitems_bytes);
    free(full_chunk);
    return nitems_bytes;
  }

  struct thread_context* scontext = serial_context_get(context);
  BLOSC_ERROR_NULL(scontext, BLOSC2_ERROR_THREAD_CREATE);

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
      // The items in this block
      scontext->zfp_cell_start = startb / context->typesize;
      scontext->zfp_cell_nitems = bsize2 / context->typesize;
    }
#endif /* HAVE_ZFP */

    /* Do the actual data copy */
    // Regular decompression.  Put results in tmp2.
    // If the items are exactly this block, decompress it in destination and avoid a copy
    bool get_single_block = ((ntbytes == 0) && (startb == 0) && (bsize == nitems_bytes));
    uint8_t* tmp2 = get_single_block ? dest : scontext->tmp2;

    // If memcpyed we don't have a bstarts section (because it is not needed)
    int32_t src_offset = memcpyed ?
      context->header_overhead + j * header->blocksize : sw32_(bstarts + j);

    int32_t cbytes = blosc_d(scontext, bsize, leftoverblock, memcpyed,
                             src, srcsize, src_offset, j,
                             tmp2, 0, scontext->tmp, scontext->tmp3);
    if (cbytes < 0) {
      ntbytes = cbytes;
      break;
    }
    if (!get_single_block) {
      /* Copy to destination.  When ZFP decoded just the requested items (a single
         cell), they are at the start of tmp2, else the whole block was decoded. */
      bool zfp_cell = (scontext->zfp_cell_nitems > 0) && (cbytes == bsize2);
      memcpy((uint8_t *) dest + ntbytes, tmp2 + (zfp_cell ? 0 : startb), (unsigned int) bsize2);
    }
    ntbytes += bsize2;
  }

  scontext->zfp_cell_nitems = 0;
  serial_context_put(scontext);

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

  /* Call the actual getitem function */
  result = _blosc_getitem(context, header, src, srcsize, start, nitems, dest, destsize);
  if (context->bspans != NULL) {
    free(context->bspans);
    context->bspans = NULL;
  }
  return result;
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
        !blosc2_checked_mul_size((size_t)context->nblocks, sizeof(int32_t), &bstarts_nbytes) ||
        !blosc2_checked_add_size((size_t)context->header_overhead, bstarts_nbytes, &bstarts_end) ||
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

  if (filters_contain(context->filters, BLOSC_DELTA)) {
    uint8_t* full_chunk = malloc((size_t)header.nbytes);
    if (full_chunk == NULL) {
      return BLOSC2_ERROR_MEMORY_ALLOC;
    }
    int dbytes = blosc2_decompress_ctx(context, src, srcsize, full_chunk, header.nbytes);
    context->dest = dest;
    context->destsize = destsize;
    if (dbytes < 0 || dbytes != header.nbytes) {
      free(full_chunk);
      return dbytes < 0 ? dbytes : BLOSC2_ERROR_DATA;
    }
    memcpy(dest, full_chunk + (int64_t)nblock * context->blocksize, (size_t)bsize);
    free(full_chunk);
    return bsize;
  }

  struct thread_context* scontext = serial_context_get(context);
  BLOSC_ERROR_NULL(scontext, BLOSC2_ERROR_THREAD_CREATE);

  int32_t* bstarts = (int32_t*)((uint8_t*)src + context->header_overhead);
  int32_t src_offset = memcpyed ?
      context->header_overhead + nblock * context->blocksize : sw32_(bstarts + nblock);
  int nbytes = blosc_d(scontext, bsize, leftoverblock, memcpyed,
                       src, srcsize, src_offset, nblock,
                       (uint8_t*)dest, 0, scontext->tmp, scontext->tmp3);
  serial_context_put(scontext);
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

  if (fit_thread_context(thcontext, context) < 0) {
    blosc2_pthread_mutex_lock(&context->count_mutex);
    context->thread_giveup_code = BLOSC2_ERROR_MEMORY_ALLOC;
    blosc2_pthread_mutex_unlock(&context->count_mutex);
    if (!compress) {
      delta_release_dref(context);
    }
    return;
  }

  tmp = thcontext->tmp;
  tmp2 = thcontext->tmp2;
  tmp3 = thcontext->tmp3;

  bool vlblocks = (context->blosc2_flags2 & BLOSC2_VL_BLOCKS) != 0;
  bool memcpyed = context->header_flags & (uint8_t)BLOSC_MEMCPYED;
  if (!context->do_compress && context->special_type) {
    memcpyed = true;
  }

  /* Let faster workers claim more blocks when decode costs or core speeds differ. */
  bool static_schedule = memcpyed && context->block_maskout == NULL;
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
      if (nblock_ == 0 || cbytes < 0) {
        delta_release_dref(context);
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

static void job_set_giveup(struct blosc_job_group *job, int code) {
  int expected = 1;
  __atomic_compare_exchange_n(&job->giveup_code, &expected, code, false,
                              __ATOMIC_RELEASE, __ATOMIC_RELAXED);
}

static void job_set_fatal_error(struct blosc_job_group *job, int code) {
  int expected = __atomic_load_n(&job->giveup_code, __ATOMIC_RELAXED);
  while (expected >= 0 &&
         !__atomic_compare_exchange_n(&job->giveup_code, &expected, code, false,
                                      __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {
  }
}

static int32_t claim_job_block(struct blosc_job_group *job) {
  if (__atomic_load_n(&job->giveup_code, __ATOMIC_RELAXED) <= 0) {
    return INT32_MAX;
  }
  int64_t n = __atomic_fetch_add(&job->next_block, 1, __ATOMIC_RELAXED);
  return n < INT32_MAX ? (int32_t)n : INT32_MAX;
}

/* Non-Windows implementation: uses the job-group struct for thread coordination. */
static void t_blosc_do_job(void *ctxt) {
  struct thread_context* thcontext = (struct thread_context*)ctxt;
  blosc2_context* context = thcontext->parent_context;
  struct blosc_job_group* job = context->job;
  int32_t cbytes;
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

  if (fit_thread_context(thcontext, context) < 0) {
    job_set_fatal_error(job, BLOSC2_ERROR_MEMORY_ALLOC);
    if (!compress) {
      delta_release_dref(context);
    }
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
    tblocks = nblocks / job->workers;
    leftover2 = nblocks % job->workers;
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
    if (job->static_schedule &&
        __atomic_load_n(&job->giveup_code, __ATOMIC_RELAXED) <= 0) {
      break;
    }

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
      if (nblock_ == 0 || cbytes < 0) {
        delta_release_dref(context);
      }
    }

    if (cbytes < 0) {
      job_set_giveup(job, cbytes);
      break;
    }

    if (__atomic_load_n(&job->giveup_code, __ATOMIC_RELAXED) <= 0) {
      break;
    }
    if (compress && !memcpyed) {
      if (cbytes == 0) {
        job_set_giveup(job, 0);
        break;
      }
      int64_t ntdest64 = __atomic_fetch_add(&job->output_bytes, (int64_t)cbytes, __ATOMIC_RELAXED);
      if (ntdest64 + (int64_t)cbytes > (int64_t)maxbytes) {
        job_set_giveup(job, 0);
        break;
      }
      if (!(context->use_dict && context->dict_cdict == NULL)) {
        _sw32(bstarts + nblock_, (int32_t)ntdest64);
      }
      memcpy(dest + ntdest64, tmp2, (size_t)cbytes);
    }
    else if (!job->static_schedule) {
      __atomic_fetch_add(&job->output_bytes, (int64_t)cbytes, __ATOMIC_RELAXED);
    }

    if (job->static_schedule) {
      nblock_++;
    }
    else {
      nblock_ = claim_job_block(job);
    }
  }

job_done:
  if (__atomic_sub_fetch(&job->active_workers, 1, __ATOMIC_ACQ_REL) == 0) {
    if (job->static_schedule &&
        __atomic_load_n(&job->giveup_code, __ATOMIC_ACQUIRE) > 0) {
      int64_t total = context->sourcesize;
      if (compress) {
        total += context->header_overhead;
      }
      __atomic_store_n(&job->output_bytes, total, __ATOMIC_RELEASE);
    }
    if (context->thread_backend == BLOSC_BACKEND_CALLBACK) {
      blosc2_pthread_mutex_lock(&job->mutex);
      job->completed = true;
      blosc2_pthread_cond_broadcast(&job->completion_cv);
      blosc2_pthread_mutex_unlock(&job->mutex);
    }
  }
}

#endif  /* _WIN32 */

static void job_group_init(struct blosc_job_group *job, blosc2_context *context) {
  memset(job, 0, sizeof(*job));
  job->context = context;
  job->workers = context ? context->nthreads : 1;
  job->next_block = 0;
  job->giveup_code = 1;
  job->dref_not_init = 1;
  if (context != NULL) {
    job->output_bytes = context->output_bytes;
    bool compress = context->do_compress != 0;
    bool memcpyed = context->header_flags & (uint8_t)BLOSC_MEMCPYED;
    if (!compress && context->special_type) {
      memcpyed = true;
    }
    /* Let faster workers claim more blocks when decode costs or core speeds differ. */
    job->static_schedule = memcpyed && context->block_maskout == NULL;
    job->has_delta_sync = !compress;
  }
  blosc2_pthread_mutex_init(&job->mutex, NULL);
  if (job->has_delta_sync) {
    blosc2_pthread_mutex_init(&job->delta_mutex, NULL);
    blosc2_pthread_cond_init(&job->delta_cv, NULL);
  }
  blosc2_pthread_cond_init(&job->completion_cv, NULL);
}

static void job_group_destroy(struct blosc_job_group *job) {
  blosc2_pthread_mutex_destroy(&job->mutex);
  if (job->has_delta_sync) {
    blosc2_pthread_mutex_destroy(&job->delta_mutex);
    blosc2_pthread_cond_destroy(&job->delta_cv);
  }
  blosc2_pthread_cond_destroy(&job->completion_cv);
}

#if !defined(_WIN32)
static void wait_job_completion(struct blosc_job_group *job) {
  for (int spin = 0; spin < 30000; spin++) {
    if (__atomic_load_n(&job->wait_state, __ATOMIC_ACQUIRE) == 2) {
      return;
    }
    blosc_cpu_pause();
  }
  blosc2_pthread_mutex_lock(&job->mutex);
  int32_t expected = 0;
  if (__atomic_compare_exchange_n(&job->wait_state, &expected, 1, false,
                                  __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
    while (!job->completed) {
      blosc2_pthread_cond_wait(&job->completion_cv, &job->mutex);
    }
  }
  blosc2_pthread_mutex_unlock(&job->mutex);
}

static void* shared_pool_worker(void* arg) {
  struct thread_context* thcontext = (struct thread_context*)arg;
  struct blosc_shared_pool* pool = thcontext->owner_pool;

  while (1) {
    struct blosc_job_group* job = NULL;
    int32_t logical_tid = 0;

    for (int spin = 0; spin < 12000; spin++) {
      int32_t rem = __atomic_load_n(&pool->fast_remaining, __ATOMIC_ACQUIRE);
      if (rem > 0) {
        if (__atomic_compare_exchange_n(&pool->fast_remaining, &rem, rem - 1, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
          job = pool->fast_job;
          logical_tid = pool->fast_workers - rem;
          break;
        }
        continue;
      }
      if (__atomic_load_n(&pool->queued_jobs, __ATOMIC_ACQUIRE) > 0 ||
          __atomic_load_n(&pool->shutdown, __ATOMIC_ACQUIRE) != 0) {
        break;
      }
#if !defined(_WIN32)
      blosc_cpu_pause();
#endif
    }

    if (job == NULL) {
      blosc2_pthread_mutex_lock(&pool->mutex);
      while (!__atomic_load_n(&pool->shutdown, __ATOMIC_RELAXED) &&
             pool->job_queue_head == NULL) {
        int32_t rem = __atomic_load_n(&pool->fast_remaining, __ATOMIC_ACQUIRE);
        if (rem > 0 &&
            __atomic_compare_exchange_n(&pool->fast_remaining, &rem, rem - 1, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
          job = pool->fast_job;
          logical_tid = pool->fast_workers - rem;
          break;
        }
        __atomic_fetch_add(&pool->sleeping_workers, 1, __ATOMIC_SEQ_CST);
        if (__atomic_load_n(&pool->fast_remaining, __ATOMIC_SEQ_CST) == 0 &&
            !__atomic_load_n(&pool->shutdown, __ATOMIC_RELAXED) &&
            pool->job_queue_head == NULL) {
          blosc2_pthread_cond_wait(&pool->work_cv, &pool->mutex);
        }
        __atomic_fetch_sub(&pool->sleeping_workers, 1, __ATOMIC_RELAXED);
      }
      if (job == NULL) {
        if (__atomic_load_n(&pool->shutdown, __ATOMIC_RELAXED)) {
          blosc2_pthread_mutex_unlock(&pool->mutex);
          break;
        }
        struct blosc_job_queue_entry* entry = pool->job_queue_head;
        job = entry->job;
        logical_tid = entry->logical_tid;
        pool->job_queue_head = entry->next;
        if (pool->job_queue_head == NULL) {
          pool->job_queue_tail = NULL;
        }
        __atomic_sub_fetch(&pool->queued_jobs, 1, __ATOMIC_RELEASE);
      }
      blosc2_pthread_mutex_unlock(&pool->mutex);
    }

    thcontext->parent_context = job->context;
    thcontext->tid = logical_tid;
    shared_pool_worker_depth++;
    if (job->generic_dojob != NULL) {
      job->generic_dojob((uint8_t *)job->generic_jobdata +
                         (size_t)logical_tid * job->generic_elsize);
    }
    else {
      t_blosc_do_job(thcontext);
    }
    shared_pool_worker_depth--;
    thcontext->parent_context = NULL;

    /* Signal job completion only on the last worker.
     * If wait_state was 0 (main spinning), do NOT touch job after exchange. */
    if (__atomic_sub_fetch(&job->pending_workers, 1, __ATOMIC_ACQ_REL) == 0) {
      int32_t prev = __atomic_exchange_n(&job->wait_state, 2, __ATOMIC_ACQ_REL);
      if (prev == 1) {
        blosc2_pthread_mutex_lock(&job->mutex);
        job->completed = true;
        blosc2_pthread_cond_signal(&job->completion_cv);
        blosc2_pthread_mutex_unlock(&job->mutex);
      }
    }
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
  int32_t num_workers = nthreads > 1 ? nthreads - 1 : 1;
  struct blosc_shared_pool *pool = (struct blosc_shared_pool *)my_malloc(sizeof(*pool));
  BLOSC_ERROR_NULL(pool, BLOSC2_ERROR_MEMORY_ALLOC);
  memset(pool, 0, sizeof(*pool));
  pool->nthreads = nthreads;
  pool->num_workers = num_workers;
  blosc2_pthread_mutex_init(&pool->mutex, NULL);
  blosc2_pthread_cond_init(&pool->work_cv, NULL);
  pool->threads = (blosc2_pthread_t*)my_malloc((size_t)num_workers * sizeof(blosc2_pthread_t));
  if (pool->threads == NULL) { rc = BLOSC2_ERROR_MEMORY_ALLOC; goto error; }
  pool->thread_contexts = (struct thread_context*)my_malloc((size_t)num_workers * sizeof(struct thread_context));
  if (pool->thread_contexts == NULL) { rc = BLOSC2_ERROR_MEMORY_ALLOC; goto error; }
  memset(pool->thread_contexts, 0, (size_t)num_workers * sizeof(struct thread_context));
#if !defined(_WIN32)
  pthread_attr_init(&pool->ct_attr);
  pthread_attr_setdetachstate(&pool->ct_attr, PTHREAD_CREATE_JOINABLE);
  attr_inited = true;
#endif
  for (int32_t tid = 0; tid < num_workers; ++tid) {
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
    __atomic_store_n(&pool->shutdown, 1, __ATOMIC_RELEASE);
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
  blosc2_pthread_cond_destroy(&pool->work_cv);
  blosc2_pthread_mutex_destroy(&pool->mutex);
  my_free(pool);
  return rc;
}

static void destroy_shared_pool(struct blosc_shared_pool *pool) {
  void *status;

  blosc2_pthread_mutex_lock(&pool->mutex);
  __atomic_store_n(&pool->shutdown, 1, __ATOMIC_RELEASE);
  blosc2_pthread_cond_broadcast(&pool->work_cv);
  blosc2_pthread_mutex_unlock(&pool->mutex);

  for (int32_t t = 0; t < pool->num_workers; ++t) {
    blosc2_pthread_join(pool->threads[t], &status);
  }
#if !defined(_WIN32)
  pthread_attr_destroy(&pool->ct_attr);
#endif
  my_free(pool->threads);
  my_free(pool->thread_contexts);
  blosc2_pthread_cond_destroy(&pool->work_cv);
  blosc2_pthread_mutex_destroy(&pool->mutex);
  my_free(pool);
}

/* Destroy a list of pools linked by their `next` field */
static void destroy_shared_pools(struct blosc_shared_pool *pool) {
  while (pool != NULL) {
    struct blosc_shared_pool *next = pool->next;
    destroy_shared_pool(pool);
    pool = next;
  }
}

/* Unlink the pools no context uses, except the first `keep` of them in the
   registry, and return them as a list for destroy_shared_pools(), which joins
   their threads (call it after unlocking pool_registry_mutex).  No job can be
   queued on an unused pool: a context enqueues only while attached, and waits
   for its jobs before it detaches. */
static struct blosc_shared_pool *unlink_unused_pools_locked(int keep) {
  struct blosc_shared_pool *unused = NULL;
  struct blosc_shared_pool **prev = &shared_pools;
  while (*prev != NULL) {
    struct blosc_shared_pool *pool = *prev;
    if (pool->context_refs == 0) {
      if (keep == 0) {
        *prev = pool->next;
        pool->next = unused;
        unused = pool;
        continue;
      }
      keep--;
    }
    prev = &pool->next;
  }
  return unused;
}

static int acquire_shared_pool_ref(int16_t nthreads, struct blosc_shared_pool **pool_out,
                                   int32_t *epoch_out) {
  struct blosc_shared_pool *pool;

  blosc2_init();
  static_lock(&pool_registry_mutex);
  pool = find_shared_pool_locked(nthreads);
  if (pool == NULL) {
    int rc = create_shared_pool(nthreads, &pool);
    if (rc < 0) {
      static_unlock(&pool_registry_mutex);
      return rc;
    }
    pool->next = shared_pools;
    shared_pools = pool;
  }
  pool->context_refs++;
  *pool_out = pool;
  *epoch_out = load_acquire_int(&g_destroy_count);
  static_unlock(&pool_registry_mutex);
  return 0;
}

static void release_shared_pool_ref(struct blosc_shared_pool *pool, int32_t epoch) {
  if (pool == NULL) {
    return;
  }
  static_lock(&pool_registry_mutex);
  if (epoch != load_acquire_int(&g_destroy_count)) {
    /* Check under the process-lifetime registry lock: destruction cannot
     * invalidate the pool between this check and the refcount update. */
    static_unlock(&pool_registry_mutex);
    return;
  }

  /* A pool that no context uses any more stays registered for the next
   * contexts with the same nthreads: contexts that live for one call
   * (python-blosc2's compress2()/decompress2(), BLOSC_NOLOCK) would otherwise
   * start and join all of its threads every time.  The most recently
   * released unused pools are kept, the others destroyed (the pool moves to
   * the front of the registry); blosc2_free_resources() destroys all. */
  struct blosc_shared_pool *unused = NULL;
  pool->context_refs--;
  if (pool->context_refs == 0) {
    struct blosc_shared_pool **prev = &shared_pools;
    while (*prev != NULL && *prev != pool) {
      prev = &(*prev)->next;
    }
    if (*prev == pool) {
      *prev = pool->next;
      pool->next = shared_pools;
      shared_pools = pool;
    }
    unused = unlink_unused_pools_locked(BLOSC2_UNUSED_POOLS_MAX);
  }
  static_unlock(&pool_registry_mutex);
  destroy_shared_pools(unused);
}

static int attach_shared_pool(blosc2_context *context) {
  struct blosc_shared_pool *pool = NULL;
  int32_t epoch = 0;
  int rc = acquire_shared_pool_ref(context->nthreads, &pool, &epoch);
  if (rc < 0) {
    return rc;
  }
  context->thread_pool = pool;
  context->thread_backend = BLOSC_BACKEND_SHARED_POOL;
  context->threads_started = context->nthreads;
  context->pool_epoch = epoch;
  return 0;
}

#else  /* _WIN32 */

static struct blosc_shared_pool *unlink_unused_pools_locked(int keep) {
  BLOSC_UNUSED_PARAM(keep);
  return NULL;
}

static void destroy_shared_pools(struct blosc_shared_pool *pool) {
  BLOSC_UNUSED_PARAM(pool);
}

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
#else
  /* The persistent shared pool is a POSIX backend, not a Windows context. */
  else if (context->thread_backend == BLOSC_BACKEND_SHARED_POOL && context->thread_pool != NULL) {
    release_shared_pool_ref(context->thread_pool, context->pool_epoch);
    context->thread_pool = NULL;
  }
#endif  /* _WIN32 */

  context->threads_started = 0;
  context->thread_backend = BLOSC_BACKEND_SERIAL;
  return 0;
}

#if !defined(_WIN32)
static int submit_shared_pool_job(struct blosc_shared_pool *pool,
                                  struct blosc_job_group *job,
                                  int32_t workers,
                                  void (*main_fn)(void *),
                                  void *main_arg) {
  int32_t pool_workers = workers - 1;
  job->active_workers = workers;
  job->workers = workers;
  job->pending_workers = pool_workers;

  if (pool_workers > 0) {
    int32_t expected_free = 0;
    if (__atomic_compare_exchange_n(&pool->fast_in_use, &expected_free, 1, false,
                                    __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
      pool->fast_job = job;
      pool->fast_workers = workers;
      __atomic_store_n(&pool->fast_remaining, pool_workers, __ATOMIC_SEQ_CST);
      if (__atomic_load_n(&pool->sleeping_workers, __ATOMIC_SEQ_CST) > 0 &&
          __atomic_load_n(&pool->fast_remaining, __ATOMIC_ACQUIRE) > 0) {
        blosc2_pthread_mutex_lock(&pool->mutex);
        bool wake = __atomic_load_n(&pool->sleeping_workers, __ATOMIC_RELAXED) > 0 &&
                    __atomic_load_n(&pool->fast_remaining, __ATOMIC_ACQUIRE) > 0;
        blosc2_pthread_mutex_unlock(&pool->mutex);
        if (wake) {
          blosc2_pthread_cond_broadcast(&pool->work_cv);
        }
      }
      shared_pool_worker_depth++;
      main_fn(main_arg);
      shared_pool_worker_depth--;
      wait_job_completion(job);
      pool->fast_job = NULL;
      __atomic_store_n(&pool->fast_in_use, 0, __ATOMIC_RELEASE);
    }
    else {
      struct blosc_job_queue_entry stack_entries[64];
      struct blosc_job_queue_entry *entries = stack_entries;
      if (pool_workers > 64) {
        entries = (struct blosc_job_queue_entry *)my_malloc((size_t)pool_workers * sizeof(*entries));
        if (entries == NULL) {
          return BLOSC2_ERROR_MEMORY_ALLOC;
        }
      }
      for (int32_t tid = 0; tid < pool_workers; ++tid) {
        entries[tid].job = job;
        entries[tid].logical_tid = tid + 1;
        entries[tid].next = (tid + 1 < pool_workers) ? &entries[tid + 1] : NULL;
      }

      blosc2_pthread_mutex_lock(&pool->mutex);
      if (pool->job_queue_tail != NULL) {
        pool->job_queue_tail->next = &entries[0];
      }
      else {
        pool->job_queue_head = &entries[0];
      }
      pool->job_queue_tail = &entries[pool_workers - 1];
      __atomic_add_fetch(&pool->queued_jobs, pool_workers, __ATOMIC_SEQ_CST);
      bool wake = __atomic_load_n(&pool->sleeping_workers, __ATOMIC_RELAXED) > 0;
      blosc2_pthread_mutex_unlock(&pool->mutex);
      if (wake) {
        blosc2_pthread_cond_broadcast(&pool->work_cv);
      }

      shared_pool_worker_depth++;
      main_fn(main_arg);
      shared_pool_worker_depth--;
      wait_job_completion(job);
      if (entries != stack_entries) {
        my_free(entries);
      }
    }
  }
  else {
    job->wait_state = 2;
    job->completed = true;
    shared_pool_worker_depth++;
    main_fn(main_arg);
    shared_pool_worker_depth--;
  }
  return BLOSC2_ERROR_SUCCESS;
}

static int run_parallel_shared_pool(int16_t nthreads, void (*dojob)(void *),
                                    size_t jobdata_elsize, void *jobdata) {
  if (shared_pool_worker_depth > 0) {
    /* Inline nested execution prevents deadlocks on fast_in_use / worker starvation. */
    for (int16_t i = 0; i < nthreads; ++i) {
      dojob((uint8_t *)jobdata + (size_t)i * jobdata_elsize);
    }
    return BLOSC2_ERROR_SUCCESS;
  }

  struct blosc_shared_pool *pool = NULL;
  int32_t epoch = 0;
  int rc = acquire_shared_pool_ref(nthreads, &pool, &epoch);
  if (rc < 0) {
    return rc;
  }

  struct blosc_job_group job;
  job_group_init(&job, NULL);
  job.generic_dojob = dojob;
  job.generic_elsize = jobdata_elsize;
  job.generic_jobdata = jobdata;
  rc = submit_shared_pool_job(pool, &job, nthreads, dojob, jobdata);
  job_group_destroy(&job);
  release_shared_pool_ref(pool, epoch);
  return rc;
}
#endif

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
    job.active_workers = context->nthreads;
    job.pending_workers = 0;
    threads_callback(threads_callback_data, t_blosc_do_job,
                     context->nthreads, sizeof(struct thread_context), (void*) context->thread_contexts);
  }
  else {
    struct blosc_shared_pool *pool = context->thread_pool;
    /* More workers than blocks cannot add useful parallel work. */
    int32_t workers = context->nthreads < context->nblocks ? context->nthreads : context->nblocks;
    /* A nested request must not wait for workers occupied by its parent job. */
    if (shared_pool_worker_depth > 0) workers = 1;
    if (workers > 0) {
      struct thread_context *main_thcontext = serial_context_get(context);
      if (main_thcontext == NULL) {
        context->job = NULL;
        job_group_destroy(&job);
        return BLOSC2_ERROR_MEMORY_ALLOC;
      }
      main_thcontext->tid = 0;
      int32_t pool_workers = workers - 1;
      main_thcontext->serial = (pool_workers == 0);
      int submit_rc = submit_shared_pool_job(pool, &job, workers, t_blosc_do_job, main_thcontext);
      main_thcontext->serial = true;
      serial_context_put(main_thcontext);
      if (submit_rc != BLOSC2_ERROR_SUCCESS) {
        context->job = NULL;
        job_group_destroy(&job);
        return submit_rc;
      }
    }
  }

  context->job = NULL;
  context->output_bytes = (int32_t)job.output_bytes;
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
  blosc2_init();
  blosc2_pthread_mutex_lock(&global_comp_mutex);
  nthreads = g_nthreads;
  blosc2_pthread_mutex_unlock(&global_comp_mutex);
  return nthreads;
}

int16_t blosc2_set_nthreads(int16_t nthreads) {
  int16_t ret;          /* the previous number of threads */

  /* Check whether the library should be initialized */
  blosc2_init();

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
  blosc2_init();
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
  blosc2_init();

  blosc2_pthread_mutex_lock(&global_comp_mutex);
  g_compressor = code;
  blosc2_pthread_mutex_unlock(&global_comp_mutex);

  return code;
}

void blosc2_set_delta(int dodelta) {
  /* Check whether the library should be initialized */
  blosc2_init();

  blosc2_pthread_mutex_lock(&global_comp_mutex);
  g_delta = dodelta;
  blosc2_pthread_mutex_unlock(&global_comp_mutex);
}

const char* blosc2_list_compressors(void) {
  /* A constant: several threads may call this at the same time */
  return BLOSC_BLOSCLZ_COMPNAME "," BLOSC_LZ4_COMPNAME "," BLOSC_LZ4HC_COMPNAME
#if defined(HAVE_ZLIB)
         "," BLOSC_ZLIB_COMPNAME
#endif /* HAVE_ZLIB */
#if defined(HAVE_ZSTD)
         "," BLOSC_ZSTD_COMPNAME
#endif /* HAVE_ZSTD */
         "," BLOSC_BLIZZ_COMPNAME;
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
  if (clibname == NULL) {
    *complib = NULL;
    *version = NULL;
    return -1;
  }

  /* complib version */
  if (clibcode == BLOSC_BLOSCLZ_LIB) {
    clibversion = BLOSCLZ_VERSION_STRING;
  }
  else if (clibcode == BLOSC_BLIZZ_LIB) {
    clibversion = BLIZZ_VERSION_STRING;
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

#if BLOSC2_HAVE_COMPUTE
/* Resolve one plain, unsplit BF16 stream in an actual (non-lazy) chunk.
 * Return 1 for representations requiring the normal decoder. */
int b2nd_nf12_stream(const uint8_t *chunk, int size, int raw, int blocksize, int block,
                     const uint8_t **stream, int *length, bool *special) {
  blosc_header h;
  int rc = read_chunk_header(chunk, size, true, &h);
  if (rc < 0) return rc;
  if (size != h.cbytes || raw != h.nbytes || h.typesize != 2 || blocksize <= 0 || raw % blocksize ||
      block < 0 || block >= raw / blocksize)
    return BLOSC2_ERROR_DATA;
  *special = ((h.blosc2_flags >> 4) & BLOSC2_SPECIAL_MASK) != 0;
  if (h.blosc2_flags || h.blosc2_flags2 || h.blocksize != blocksize) return 1;
  if (h.flags & BLOSC_MEMCPYED) {
    if (size < BLOSC_EXTENDED_HEADER_LENGTH || size - BLOSC_EXTENDED_HEADER_LENGTH != raw) return 1;
    *stream = chunk + BLOSC_EXTENDED_HEADER_LENGTH + (size_t)block * blocksize;
    *length = blocksize;
    return 0;
  }
  if ((h.flags >> 5) != BLOSC_BLIZZ_FORMAT || !(h.flags & 0x10) ||
      h.versionlz != BLOSC_BLIZZ_VERSION_FORMAT)
    return 1;
  for (int i = 0; i < BLOSC2_MAX_FILTERS; ++i)
    if (h.filters[i]) return 1;
  int nblocks = raw / blocksize;
  if (size < BLOSC_EXTENDED_HEADER_LENGTH || nblocks > (size - BLOSC_EXTENDED_HEADER_LENGTH) / 4)
    return BLOSC2_ERROR_DATA;
  int start = sw32_(chunk + BLOSC_EXTENDED_HEADER_LENGTH + 4 * (size_t)block);
  if (start < BLOSC_EXTENDED_HEADER_LENGTH + 4 * nblocks || start > size - 4) return BLOSC2_ERROR_DATA;
  int bytes = sw32_(chunk + start);
  if (bytes <= 0) return 1; /* Blosc byte-run stream. */
  if (bytes > size - start - 4 || bytes > blocksize) return BLOSC2_ERROR_DATA;
  const uint8_t *payload = chunk + start + 4;
  if (bytes != blocksize) {
    // A single chunk can mix packed BF16, ordinary Blizz and raw blocks.
    if (*payload != BLIZZ_NF12_TAG) return 1;
    payload++;
    bytes--;
  }
  *stream = payload;
  *length = bytes;
  return 0;
}
#endif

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
  blosc2_init();
  blosc2_pthread_mutex_lock(&global_comp_mutex);
  blocksize = (int)g_force_blocksize;
  blosc2_pthread_mutex_unlock(&global_comp_mutex);
  return blocksize;
}


/* Force the use of a specific blocksize.  If 0, an automatic
   blocksize will be used (the default). */
void blosc1_set_blocksize(size_t blocksize) {
  blosc2_init();
  blosc2_pthread_mutex_lock(&global_comp_mutex);
  g_force_blocksize = (int32_t)blocksize;
  blosc2_pthread_mutex_unlock(&global_comp_mutex);
}


/* Force the use of a specific split mode. */
void blosc1_set_splitmode(int mode)
{
  blosc2_init();
  blosc2_pthread_mutex_lock(&global_comp_mutex);
  g_splitmode = mode;
  blosc2_pthread_mutex_unlock(&global_comp_mutex);
}


/* Set pointer to super-chunk.  If NULL, no super-chunk will be
   reachable (the default). */
void blosc_set_schunk(blosc2_schunk* schunk) {
  blosc2_init();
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

/* Runs under g_init_lock */
static void blosc2_init_locked(void) {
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

  // BLOSC_PREFETCH=<nthreads> turns read-ahead on without touching the sources (see blosc2_set_prefetch())
  const char *prefetch_env = getenv("BLOSC_PREFETCH");
  if (prefetch_env != NULL && prefetch_env[0] != '\0') {
    long nthreads = strtol(prefetch_env, NULL, 10);
    if (nthreads > 0 && nthreads <= BLOSC2_PREFETCH_MAX_NTHREADS) {
      blosc2_set_prefetch((int) nthreads, 0, 0);
    }
  }
  // BLOSC_PREFETCH_POPULATE: of which memory-mapped frames read-ahead populates the mapping: of all (1), of none (0),
  // or, if unset or empty, of those on GPFS
  const char *populate_env = getenv("BLOSC_PREFETCH_POPULATE");
  prefetch_set_populate(populate_env != NULL && populate_env[0] != '\0' ? strtol(populate_env, NULL, 10) != 0 : -1);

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
  /* Create a global context */
  g_global_context = (blosc2_context*)my_malloc(sizeof(blosc2_context));
  memset(g_global_context, 0, sizeof(blosc2_context));
  g_global_context->nthreads = g_nthreads;
  g_global_context->new_nthreads = g_nthreads;
  blosc2_pthread_mutex_init(&g_global_context->nchunk_mutex, NULL);
  store_release_int(&g_initlib, BLOSC_STATE_INITIALIZED);
}


void blosc2_init(void) {
  /* Return if Blosc is already initialized */
  if (load_acquire_int(&g_initlib) == BLOSC_STATE_INITIALIZED) return;

#if !defined(_WIN32)
  /* Before g_init_lock is taken: from now on a fork() waits for it */
  pthread_once(&atfork_once, register_atfork);
#endif
  static_lock(&g_init_lock);
  /* Teardown drops this lock while joining prefetch workers.  Wait without
     holding it so the destroyer can finish; never reinitialize live globals. */
  while (g_initlib == BLOSC_STATE_TEARDOWN) {
#if defined(_WIN32)
    SleepConditionVariableSRW(&g_init_cv, &g_init_lock, INFINITE, 0);
#else
    pthread_cond_wait(&g_init_cv, &g_init_lock);
#endif
  }
  /* Unless another thread initialized it meanwhile */
  if (g_initlib != BLOSC_STATE_INITIALIZED) {
    blosc2_init_locked();
  }
  static_unlock(&g_init_lock);
}


static int blosc2_free_resources_locked(void) {
  /* The calling thread's temporaries (other threads free theirs at exit) */
  blosc2_tmp_cache_clear();
  int rc = release_thread_backend(g_global_context);
  /* The thread pools that no context uses (kept for reuse) */
  static_lock(&pool_registry_mutex);
  struct blosc_shared_pool *unused = unlink_unused_pools_locked(0);
  static_unlock(&pool_registry_mutex);
  destroy_shared_pools(unused);
  return rc;
}

int blosc2_free_resources(void) {
  /* Return if Blosc is not initialized */
  if (load_acquire_int(&g_initlib) != BLOSC_STATE_INITIALIZED) return BLOSC2_ERROR_FAILURE;

  static_lock(&g_init_lock);
  if (g_initlib != BLOSC_STATE_INITIALIZED) {
    static_unlock(&g_init_lock);
    return BLOSC2_ERROR_FAILURE;
  }
  int rc = blosc2_free_resources_locked();
  static_unlock(&g_init_lock);
  return rc;
}


#define BLOSC2_TMP_CACHE_SLOTS 4
#define BLOSC2_TMP_CACHE_MIN (64 * 1024)
#define BLOSC2_TMP_CACHE_MAX (64 * 1024 * 1024)

/* At most this much (temporaries plus codec state) of a serial thread_context
   is kept per thread */
#define BLOSC2_SERIAL_TLS_MAX (16 * 1024 * 1024)

#if !defined(_WIN32)
typedef struct {
  void *ptr[BLOSC2_TMP_CACHE_SLOTS];
  size_t size[BLOSC2_TMP_CACHE_SLOTS];
  /* The thread_context for serial work on this thread, lent to one context at
     a time (see serial_context_get()) */
  struct thread_context *serial;
  bool serial_busy;
} tmp_cache_t;

static pthread_key_t tmp_cache_key;
static pthread_once_t tmp_cache_once = PTHREAD_ONCE_INIT;
static bool tmp_cache_ready = false;

static void tmp_cache_release(void *arg) {
  tmp_cache_t *cache = arg;
  for (int i = 0; i < BLOSC2_TMP_CACHE_SLOTS; ++i) {
    free(cache->ptr[i]);
  }
  if (cache->serial != NULL) {
    free_thread_context(cache->serial);
  }
  free(cache);
}

static void tmp_cache_init(void) {
  tmp_cache_ready = pthread_key_create(&tmp_cache_key, tmp_cache_release) == 0;
}

static tmp_cache_t *tmp_cache_get(bool create) {
  pthread_once(&tmp_cache_once, tmp_cache_init);
  if (!tmp_cache_ready) {
    return NULL;
  }
  tmp_cache_t *cache = pthread_getspecific(tmp_cache_key);
  if (cache == NULL && create) {
    cache = calloc(1, sizeof(tmp_cache_t));
    if (cache != NULL && pthread_setspecific(tmp_cache_key, cache) != 0) {
      free(cache);
      cache = NULL;
    }
  }
  return cache;
}
#endif

#if !defined(_WIN32)
/* Bytes held by a thread_context: temporaries and codec state */
static size_t thread_context_nbytes(const struct thread_context* thread_context) {
  size_t nbytes = thread_context->tmp_nbytes +
                  (thread_context->blosclz_state != NULL ? sizeof(blosclz_state) : 0);
#if defined(HAVE_ZSTD)
  if (thread_context->zstd_cctx != NULL) {
    nbytes += ZSTD_sizeof_CCtx(thread_context->zstd_cctx);
  }
  if (thread_context->zstd_dctx != NULL) {
    nbytes += ZSTD_sizeof_DCtx(thread_context->zstd_dctx);
  }
#endif
  if (thread_context->lz4_cstream != NULL) {
    nbytes += sizeof(LZ4_stream_t);
  }
  if (thread_context->lz4hc_cstream != NULL) {
    nbytes += sizeof(LZ4_streamHC_t);
  }
  return nbytes;
}
#endif

/* Serial work needs a thread_context: 4 block-sized temporaries plus codec
   state (ZSTD contexts, LZ4 streams).  One per blosc2_context made every
   handle used with nthreads == 1 hold it until the handle was freed (~0.6 MB
   for 128 KB blocks and ZSTD), so the calling OS thread keeps one and lends it
   to whichever context works serially on it, like the shared pool keeps one per
   worker.  NULL means: use the context's own one. */
static struct thread_context* serial_context_take_tls(blosc2_context* context) {
#if !defined(_WIN32)
  int32_t ebsize = scratch_ebsize(context, context->blocksize);
  if ((size_t)4 * ebsize > BLOSC2_SERIAL_TLS_MAX) {
    return NULL;
  }
  tmp_cache_t *cache = tmp_cache_get(true);
  if (cache == NULL || cache->serial_busy) {
    return NULL;
  }
  if (cache->serial == NULL) {
    cache->serial = create_thread_context(context, 0);
    if (cache->serial == NULL) {
      return NULL;
    }
  }
  else if (fit_thread_context(cache->serial, context) < 0) {
    return NULL;
  }
  cache->serial_busy = true;
  return cache->serial;
#else
  BLOSC_UNUSED_PARAM(context);
  return NULL;
#endif
}

static void serial_context_put(struct thread_context* thread_context) {
#if !defined(_WIN32)
  tmp_cache_t *cache = tmp_cache_get(false);
  if (cache != NULL && cache->serial == thread_context) {
    blosc2_context* context = thread_context->parent_context;
    if (context->serial_context == NULL &&
        thread_context_nbytes(thread_context) > BLOSC2_SERIAL_TLS_MAX) {
      /* Grown too large to keep per thread (e.g. ZSTD compression state for
         large blocks at high levels): the context that needed it keeps it, as
         if it had always been its own, and the thread starts a new one */
      thread_context->tmp_blocksize = context->blocksize;
      context->serial_context = thread_context;
      cache->serial = NULL;
    }
    else {
      thread_context->parent_context = NULL;
    }
    cache->serial_busy = false;
  }
#else
  BLOSC_UNUSED_PARAM(thread_context);
#endif
}

void *blosc2_tmp_malloc(size_t nbytes, size_t *capacity) {
  *capacity = nbytes;
#if !defined(_WIN32)
  tmp_cache_t *cache = nbytes >= BLOSC2_TMP_CACHE_MIN ? tmp_cache_get(false) : NULL;
  if (cache != NULL) {
    // The smallest buffer that fits, and not one far larger than needed
    int best = -1;
    for (int i = 0; i < BLOSC2_TMP_CACHE_SLOTS; ++i) {
      if (cache->ptr[i] != NULL && cache->size[i] >= nbytes && cache->size[i] / 2 <= nbytes &&
          (best < 0 || cache->size[i] < cache->size[best])) {
        best = i;
      }
    }
    if (best >= 0) {
      void *ptr = cache->ptr[best];
      *capacity = cache->size[best];
      cache->ptr[best] = NULL;
      cache->size[best] = 0;
      return ptr;
    }
  }
#endif
  return malloc(nbytes);
}

void blosc2_tmp_free(void *ptr, size_t capacity) {
  if (ptr == NULL) {
    return;
  }
#if !defined(_WIN32)
  tmp_cache_t *cache = NULL;
  if (capacity >= BLOSC2_TMP_CACHE_MIN && capacity <= BLOSC2_TMP_CACHE_MAX / 2) {
    cache = tmp_cache_get(true);
  }
  if (cache != NULL) {
    // Make room by dropping the smallest buffers (each one smaller than this)
    for (;;) {
      size_t total = capacity;
      int empty = -1;
      int smallest = -1;
      for (int i = 0; i < BLOSC2_TMP_CACHE_SLOTS; ++i) {
        if (cache->ptr[i] == NULL) {
          empty = i;
          continue;
        }
        total += cache->size[i];
        if (smallest < 0 || cache->size[i] < cache->size[smallest]) {
          smallest = i;
        }
      }
      if (empty >= 0 && total <= BLOSC2_TMP_CACHE_MAX) {
        cache->ptr[empty] = ptr;
        cache->size[empty] = capacity;
        return;
      }
      if (smallest < 0 || cache->size[smallest] >= capacity) {
        break;
      }
      free(cache->ptr[smallest]);
      cache->ptr[smallest] = NULL;
      cache->size[smallest] = 0;
    }
  }
#else
  BLOSC_UNUSED_PARAM(capacity);
#endif
  free(ptr);
}

void blosc2_tmp_cache_clear(void) {
#if !defined(_WIN32)
  tmp_cache_t *cache = tmp_cache_get(false);
  if (cache != NULL) {
    for (int i = 0; i < BLOSC2_TMP_CACHE_SLOTS; ++i) {
      free(cache->ptr[i]);
      cache->ptr[i] = NULL;
      cache->size[i] = 0;
    }
    if (cache->serial != NULL && !cache->serial_busy) {
      free_thread_context(cache->serial);
      cache->serial = NULL;
    }
  }
#endif
}

size_t blosc2_tmp_cache_nbytes(void) {
  size_t nbytes = 0;
#if !defined(_WIN32)
  tmp_cache_t *cache = tmp_cache_get(false);
  if (cache != NULL) {
    for (int i = 0; i < BLOSC2_TMP_CACHE_SLOTS; ++i) {
      nbytes += cache->size[i];
    }
  }
#endif
  return nbytes;
}

/* Runs under g_init_lock with g_initlib == BLOSC_STATE_TEARDOWN */
static void blosc2_destroy_locked(void) {
  blosc2_free_resources_locked();
  blosc2_free_ctx(g_global_context);
  blosc2_tmp_cache_clear();

  /* Atomically invalidate outstanding context pointers and detach the registry.
   * A release either finishes its refcount update before this, or observes the
   * new epoch without dereferencing its stale pool.  Join outside the lock. */
  static_lock(&pool_registry_mutex);
  store_release_int(&g_destroy_count, load_acquire_int(&g_destroy_count) + 1);
  struct blosc_shared_pool *pools = shared_pools;
  shared_pools = NULL;
  static_unlock(&pool_registry_mutex);
  destroy_shared_pools(pools);

  blosc2_pthread_mutex_destroy(&global_comp_mutex);
}

bool blosc2_is_initialized(void) {
  return load_acquire_int(&g_initlib) == BLOSC_STATE_INITIALIZED;
}

void blosc2_destroy(void) {
  /* Return if Blosc is not initialized */
  if (load_acquire_int(&g_initlib) != BLOSC_STATE_INITIALIZED) return;

  static_lock(&g_init_lock);
  if (g_initlib != BLOSC_STATE_INITIALIZED) {
    static_unlock(&g_init_lock);
    return;
  }
  store_release_int(&g_initlib, BLOSC_STATE_TEARDOWN);
  static_unlock(&g_init_lock);

  /* Not under g_init_lock: a fork() holds the read-ahead pool's lock while it
     waits for g_init_lock (prefetch.c registers its fork handlers later).
     New prefetch operations and threads are blocked by blosc2_is_initialized(). */
  prefetch_destroy();

  static_lock(&g_init_lock);
  blosc2_destroy_locked();
  store_release_int(&g_initlib, BLOSC_STATE_UNINITIALIZED);
#if defined(_WIN32)
  WakeAllConditionVariable(&g_init_cv);
#else
  pthread_cond_broadcast(&g_init_cv);
#endif
  static_unlock(&g_init_lock);
}


/* Contexts */

/* Create a context for compression */
blosc2_context* blosc2_create_cctx(blosc2_cparams cparams) {
  blosc2_context* context = (blosc2_context*)my_malloc(sizeof(blosc2_context));
  BLOSC_ERROR_NULL(context, NULL);

  /* Populate the context, using zeros as default values */
  memset(context, 0, sizeof(blosc2_context));
  /* Early, so that the cleanup at `failed` can always destroy it */
  blosc2_pthread_mutex_init(&context->nchunk_mutex, NULL);
  context->do_compress = 1;   /* meant for compression */
  int selector = secondary_selector(cparams.second_codec);
  if (selector < 0 || check_secondary_format((uint8_t)selector) < 0) {
    goto failed;
  }
  context->second_codec = cparams.second_codec;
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
      goto failed;
    }
    if (context->filters[i] > BLOSC_LAST_REGISTERED_FILTER && context->filters[i] <= BLOSC2_GLOBAL_REGISTERED_FILTERS_STOP) {
      BLOSC_TRACE_ERROR("filter (%d) is not yet defined",
                        context->filters[i]);
      goto failed;
    }
  }

#if defined(HAVE_ZFP)
#include "blosc2/codecs-registry.h"
  if ((context->compcode >= BLOSC_CODEC_ZFP_FIXED_ACCURACY) && (context->compcode <= BLOSC_CODEC_ZFP_FIXED_RATE)) {
    for (int i = 0; i < BLOSC2_MAX_FILTERS; ++i) {
      if ((context->filters[i] == BLOSC_SHUFFLE) || (context->filters[i] == BLOSC_BITSHUFFLE)) {
        BLOSC_TRACE_ERROR("ZFP cannot be run in presence of SHUFFLE / BITSHUFFLE");
        goto failed;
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
      goto failed;
    }
    if (cparams.compcode2 != 0) {
      /* Wrapping fixes the inner codec; an env override must not silently swap it out. */
      BLOSC_TRACE_ERROR("BLOSC_COMPRESSOR cannot override the inner codec of a wrapped chunk.");
      free(context);
      return NULL;
    }
    context->compcode = codec;
  }
  context->compcode_meta = cparams.compcode_meta;
  context->compcode2 = cparams.compcode2;
  /* Expansion-declaring codecs are refused as inner codec at context creation
     (see initialize_context_compression), so only compcode2 is consulted here. */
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

  context->auto_blocksize = context->blocksize == 0;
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
  context->schunk = cparams.schunk;

  if (cparams.prefilter != NULL) {
    context->prefilter = cparams.prefilter;
    context->preparams = (blosc2_prefilter_params*)my_malloc(sizeof(blosc2_prefilter_params));
    if (context->preparams == NULL) {
      goto failed;
    }
    memcpy(context->preparams, cparams.preparams, sizeof(blosc2_prefilter_params));
  }

  if (cparams.tuner_id <= 0) {
    cparams.tuner_id = g_tuner;
  } else {
    for (int i = 0; i < g_ntuners; ++i) {
      if (g_tuners[i].id == cparams.tuner_id) {
        if (load_acquire_ptr(&g_tuners[i].init) == NULL) {
          if (fill_tuner(&g_tuners[i]) < 0) {
            BLOSC_TRACE_ERROR("Could not load tuner %d.", g_tuners[i].id);
            goto failed;
          }
        }
        if (g_tuners[i].init(cparams.tuner_params, context, NULL) < 0) {
          BLOSC_TRACE_ERROR("Error in user-defined tuner %d init function\n", cparams.tuner_id);
          goto failed;
        }
        goto urtunersuccess;
      }
    }
    BLOSC_TRACE_ERROR("User-defined tuner %d not found\n", cparams.tuner_id);
    goto failed;
  }
  urtunersuccess:;

  context->tuner_id = cparams.tuner_id;

  context->codec_params = cparams.codec_params;
  memcpy(context->filter_params, cparams.filter_params, BLOSC2_MAX_FILTERS * sizeof(void*));

  return context;

failed:
  my_free(context->preparams);
  blosc2_pthread_mutex_destroy(&context->nchunk_mutex);
  my_free(context);
  return NULL;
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
    if (context->postparams == NULL) {
      blosc2_pthread_mutex_destroy(&context->nchunk_mutex);
      my_free(context);
      return NULL;
    }
    memcpy(context->postparams, dparams.postparams, sizeof(blosc2_postfilter_params));
  }

  return context;
}


void blosc2_free_ctx(blosc2_context* context) {
  if (load_acquire_int(&g_initlib) == BLOSC_STATE_INITIALIZED ||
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
          if (load_acquire_ptr(&g_tuners[i].init) == NULL) {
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
  if (context->bspans != NULL) {
    free(context->bspans);
  }
  my_free(context);
}


int blosc2_ctx_get_cparams(blosc2_context *ctx, blosc2_cparams *cparams) {
  cparams->compcode = ctx->compcode;
  cparams->compcode_meta = ctx->compcode_meta;
  cparams->compcode2 = ctx->compcode2;
  cparams->second_codec = ctx->second_codec;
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


int blosc2_set_prefilter_full_write(blosc2_context *ctx, bool enabled) {
  if (ctx == NULL || !ctx->do_compress || (enabled && ctx->prefilter == NULL)) {
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  ctx->prefilter_full_write = enabled;
  return BLOSC2_ERROR_SUCCESS;
}


/* Set a maskout in decompression context */
int blosc2_set_maskout(blosc2_context *ctx, bool *maskout, int nblocks) {
  // Get rid of a possible mask here (also if the allocation below fails)
  ctx_clear_maskout(ctx);

  bool *maskout_ = malloc(nblocks);
  BLOSC_ERROR_NULL(maskout_, BLOSC2_ERROR_MEMORY_ALLOC);
  memcpy(maskout_, maskout, nblocks);
  ctx->block_maskout = maskout_;
  ctx->block_maskout_nitems = nblocks;

  return 0;
}


static void write_special_header(void* dest, blosc_header* header) {
  if (!is_little_endian()) {
    header->nbytes = bswap32_(header->nbytes);
    header->blocksize = bswap32_(header->blocksize);
    header->cbytes = bswap32_(header->cbytes);
  }
  memcpy((uint8_t*)dest, header, sizeof(*header));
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
    /* Special values are materialized without the outer codec; refuse. */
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
  write_special_header(dest, &header);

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
    /* Special values are materialized without the outer codec; refuse. */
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
  write_special_header(dest, &header);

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
    /* Special values are materialized without the outer codec; refuse. */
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
  write_special_header(dest, &header);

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
    /* Special values are materialized without the outer codec; refuse. */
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
  write_special_header(dest, &header);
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

/* Sanity bound for the per-block expansion that a codec may declare. */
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
      // The 128-159 block is reserved for the core encryption codecs; nothing may
      // register there through the generic paths.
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
  if (load_acquire_int(&g_initlib) != BLOSC_STATE_INITIALIZED) {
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
  BLOSC_ERROR_NULL(start, BLOSC2_ERROR_NULL_POINTER);
  BLOSC_ERROR_NULL(stop, BLOSC2_ERROR_NULL_POINTER);
  BLOSC_ERROR_NULL(chunks_idx, BLOSC2_ERROR_NULL_POINTER);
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
