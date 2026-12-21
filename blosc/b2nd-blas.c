/*
 * Copyright (c) 2019-present, Blosc Development Team <blosc@blosc.org>
 * All rights reserved.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */

/* This module hosts the backend-selection and accelerator-specific GEMM
 * wrappers shared by the standalone executor and the legacy binding.
 */

#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE 1
#endif
#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1
#endif
#include "threading.h"
#if defined(__APPLE__) && defined(__clang__)
/* Keep the LP64 BLAS ABI available on older deployment targets. */
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#endif
#include "b2nd_matmul.h"
#include "blosc2.h"
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#if defined(__linux__) && defined(__GLIBC__)
#include <link.h>
#endif
#endif

static int g_b2nd_matmul_backend = B2_MATMUL_BACKEND_AUTO;

typedef enum b2nd_cblas_order {
    B2_CBLAS_ROW_MAJOR = 101,
} b2nd_cblas_order;

typedef enum b2nd_cblas_transpose {
    B2_CBLAS_NO_TRANS = 111,
    B2_CBLAS_TRANS = 112,
} b2nd_cblas_transpose;

typedef void (*b2nd_cblas_sgemm_fn)(
    int Order, int TransA, int TransB, int M, int N, int K,
    float alpha, const float *A, int lda, const float *B, int ldb,
    float beta, float *C, int ldc
);
typedef void (*b2nd_cblas_dgemm_fn)(
    int Order, int TransA, int TransB, int M, int N, int K,
    double alpha, const double *A, int lda, const double *B, int ldb,
    double beta, double *C, int ldc
);

typedef void (*b2nd_cblas_sgemv_fn)(int, int, int, int, float, const float *, int,
                                     const float *, int, float, float *, int);
typedef void (*b2nd_cblas_dgemv_fn)(int, int, int, int, double, const double *, int,
                                     const double *, int, double, double *, int);
typedef float (*b2nd_cblas_sdot_fn)(int, const float *, int, const float *, int);
typedef double (*b2nd_cblas_ddot_fn)(int, const double *, int, const double *, int);
static unsigned (*g_accelerate_get_threads)(void);
static int (*g_accelerate_set_threads)(unsigned);
static int (*g_mkl_local_threads)(int);
static int (*g_openblas_threads)(void);
static b2nd_cblas_sdot_fn g_sdot;
static b2nd_cblas_ddot_fn g_ddot;
typedef void (*b2nd_cblas_complex_fn)(int, int, int, int, int, int, const void *,
    const void *, int, const void *, int, const void *, void *, int);
static b2nd_cblas_complex_fn g_cgemm, g_zgemm;
static b2nd_cblas_sgemv_fn g_sgemv;
static b2nd_cblas_dgemv_fn g_dgemv;
#define B2_CBLAS_MAX_CANDIDATES 16

static char *g_b2nd_cblas_candidates[B2_CBLAS_MAX_CANDIDATES];
static int g_b2nd_cblas_ncandidates = 0;
static int g_b2nd_cblas_initialized = 0;
static int g_b2nd_cblas_available = 0;
static bool g_blas_isolated = false;
static const char *g_b2nd_cblas_path = NULL;

#if defined(_WIN32)
static HMODULE g_b2nd_cblas_handle = NULL;
#else
static void *g_b2nd_cblas_handle = NULL;
#endif

static b2nd_cblas_sgemm_fn g_b2nd_cblas_sgemm = NULL;
static b2nd_cblas_dgemm_fn g_b2nd_cblas_dgemm = NULL;

static void load_cblas_symbols(void *handle) {
#if defined(_WIN32)
#define SYMBOL(name) (void *)GetProcAddress((HMODULE)handle, name)
#else
#define SYMBOL(name) dlsym(handle, name)
#endif
    g_b2nd_cblas_sgemm = (b2nd_cblas_sgemm_fn)SYMBOL("cblas_sgemm");
    g_b2nd_cblas_dgemm = (b2nd_cblas_dgemm_fn)SYMBOL("cblas_dgemm");
    g_sgemv = (b2nd_cblas_sgemv_fn)SYMBOL("cblas_sgemv");
    g_dgemv = (b2nd_cblas_dgemv_fn)SYMBOL("cblas_dgemv");
    g_sdot = (b2nd_cblas_sdot_fn)SYMBOL("cblas_sdot");
    g_ddot = (b2nd_cblas_ddot_fn)SYMBOL("cblas_ddot");
    g_cgemm = (b2nd_cblas_complex_fn)SYMBOL("cblas_cgemm");
    g_zgemm = (b2nd_cblas_complex_fn)SYMBOL("cblas_zgemm");
    g_mkl_local_threads = (int (*)(int))SYMBOL("mkl_set_num_threads_local");
    g_openblas_threads = (int (*)(void))SYMBOL("openblas_get_num_threads");
#undef SYMBOL
}

#if defined(__APPLE__)
static void load_accelerate_controls(void) {
    g_accelerate_get_threads = (unsigned (*)(void))dlsym(RTLD_DEFAULT,"BLASGetThreading");
    g_accelerate_set_threads = (int (*)(unsigned))dlsym(RTLD_DEFAULT,"BLASSetThreading");
}
#endif

static void clear_cblas_symbols(void) {
    g_sdot = NULL; g_ddot = NULL;
    g_cgemm = NULL; g_zgemm = NULL;
    g_mkl_local_threads = NULL; g_openblas_threads = NULL;
    g_sgemv = NULL;
    g_dgemv = NULL;
    g_b2nd_cblas_sgemm = NULL;
    g_b2nd_cblas_dgemm = NULL;
}

static void b2nd_reset_cblas_state(void) {
    g_b2nd_cblas_initialized = 0;
    g_b2nd_cblas_available = 0;
    g_blas_isolated = false;
    g_b2nd_cblas_path = NULL;
    clear_cblas_symbols();
    if (g_b2nd_cblas_handle != NULL) {
#if defined(_WIN32)
        FreeLibrary(g_b2nd_cblas_handle);
#else
        dlclose(g_b2nd_cblas_handle);
#endif
        g_b2nd_cblas_handle = NULL;
    }
}

void b2nd_clear_cblas_candidates(void) {
    int i;
    for (i = 0; i < g_b2nd_cblas_ncandidates; ++i) {
        free(g_b2nd_cblas_candidates[i]);
        g_b2nd_cblas_candidates[i] = NULL;
    }
    g_b2nd_cblas_ncandidates = 0;
    b2nd_reset_cblas_state();
}

int b2nd_add_cblas_candidate(const char *path) {
    size_t len;
    char *copy;
    if (path == NULL || path[0] == '\0') {
        return -1;
    }
    if (g_b2nd_cblas_ncandidates >= B2_CBLAS_MAX_CANDIDATES) {
        return -1;
    }
    len = strlen(path);
    copy = (char *)malloc(len + 1);
    if (copy == NULL) {
        return -1;
    }
    memcpy(copy, path, len + 1);
    g_b2nd_cblas_candidates[g_b2nd_cblas_ncandidates++] = copy;
    BLOSC_TRACE_INFO("matmul cblas candidate: %s", copy);
    b2nd_reset_cblas_state();
    return 0;
}

#if defined(__linux__) && defined(__GLIBC__)
static void *private_openblas(const char *path) {
    /* Load into the private namespace first: loading OpenBLAS in the main
     * namespace runs its constructor there and leaks when that copy closes. */
    void *handle = dlmopen(LM_ID_NEWLM, path, RTLD_NOW | RTLD_LOCAL);
    if (!handle) return NULL;
    void (*set_threads)(int) = (void (*)(int))dlsym(handle, "openblas_set_num_threads");
    int (*get_threads)(void) = (int (*)(void))dlsym(handle, "openblas_get_num_threads");
    if (set_threads && get_threads && dlsym(handle, "cblas_sgemm") && dlsym(handle, "cblas_dgemm") &&
        dlsym(handle, "cblas_sgemv") && dlsym(handle, "cblas_dgemv")) {
        set_threads(1);
        if (get_threads() == 1) return handle;
    }
    dlclose(handle);
    return NULL;
}
#endif

static int init_cblas(void) {
    int i;
    if (!g_b2nd_cblas_ncandidates) {
#if defined(_WIN32)
        b2nd_add_cblas_candidate("libopenblas.dll");
        b2nd_add_cblas_candidate("mkl_rt.dll");
#elif !defined(__APPLE__) && !defined(__EMSCRIPTEN__)
        b2nd_add_cblas_candidate("libopenblas.so.0");
        b2nd_add_cblas_candidate("libcblas.so.3");
        b2nd_add_cblas_candidate("libblas.so.3");
#endif
    }
    if (g_b2nd_cblas_initialized) {
        return g_b2nd_cblas_available;
    }
    g_b2nd_cblas_initialized = 1;
    for (i = 0; i < g_b2nd_cblas_ncandidates; ++i) {
#if defined(_WIN32)
        HMODULE handle = LoadLibraryA(g_b2nd_cblas_candidates[i]);
        if (handle == NULL) {
            BLOSC_TRACE_INFO("matmul cblas reject: failed to load %s", g_b2nd_cblas_candidates[i]);
            continue;
        }
        load_cblas_symbols(handle);
        if (g_b2nd_cblas_sgemm != NULL && g_b2nd_cblas_dgemm != NULL) {
            g_b2nd_cblas_handle = handle;
            g_b2nd_cblas_path = g_b2nd_cblas_candidates[i];
            g_b2nd_cblas_available = 1;
            BLOSC_TRACE_INFO("matmul cblas selected: %s", g_b2nd_cblas_path);
            return 1;
        }
        BLOSC_TRACE_INFO("matmul cblas reject: missing cblas_sgemm/cblas_dgemm in %s", g_b2nd_cblas_candidates[i]);
        FreeLibrary(handle);
#else
#if defined(__linux__) && defined(__GLIBC__)
        /* Own the BLAS pool without changing NumPy's process-global provider. */
        void *handle = private_openblas(g_b2nd_cblas_candidates[i]);
        if (handle != NULL) {
            g_blas_isolated = true;
        } else {
            handle = dlopen(g_b2nd_cblas_candidates[i], RTLD_NOW | RTLD_LOCAL);
            if (handle == NULL) {
                BLOSC_TRACE_INFO("matmul cblas reject: failed to load %s", g_b2nd_cblas_candidates[i]);
                continue;
            }
        }
#else
        void *handle = dlopen(g_b2nd_cblas_candidates[i], RTLD_NOW | RTLD_LOCAL);
        if (handle == NULL) {
            BLOSC_TRACE_INFO("matmul cblas reject: failed to load %s", g_b2nd_cblas_candidates[i]);
            continue;
        }
#endif
        load_cblas_symbols(handle);
        if (g_b2nd_cblas_sgemm != NULL && g_b2nd_cblas_dgemm != NULL) {
            g_b2nd_cblas_handle = handle;
            g_b2nd_cblas_path = g_b2nd_cblas_candidates[i];
            g_b2nd_cblas_available = 1;
            BLOSC_TRACE_INFO("matmul cblas selected: %s", g_b2nd_cblas_path);
            return 1;
        }
        BLOSC_TRACE_INFO("matmul cblas reject: missing cblas_sgemm/cblas_dgemm in %s", g_b2nd_cblas_candidates[i]);
        dlclose(handle);
        g_blas_isolated = false;
        clear_cblas_symbols();
#endif
    }
    BLOSC_TRACE_INFO("matmul cblas unavailable after probing %d candidate(s)", g_b2nd_cblas_ncandidates);
    return 0;
}

int b2nd_init_cblas(void) {
#if defined(_WIN32)
    static SRWLOCK lock = SRWLOCK_INIT;
    AcquireSRWLockExclusive(&lock);
#else
    static blosc2_pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    blosc2_pthread_mutex_lock(&lock);
#endif
    int available = init_cblas();
#if defined(_WIN32)
    ReleaseSRWLockExclusive(&lock);
#else
    blosc2_pthread_mutex_unlock(&lock);
#endif
    return available;
}

int b2nd_has_accelerate(void) {
#if defined(__APPLE__)
    return 1;
#else
    return 0;
#endif
}

int b2nd_has_cblas(void) {
#if defined(__APPLE__) || defined(EMSCRIPTEN)
    return 0;
#else
    return b2nd_init_cblas();
#endif
}

void b2nd_set_matmul_backend(int backend) {
    switch (backend) {
        case B2_MATMUL_BACKEND_AUTO:
        case B2_MATMUL_BACKEND_NAIVE:
        case B2_MATMUL_BACKEND_ACCELERATE:
        case B2_MATMUL_BACKEND_CBLAS:
            g_b2nd_matmul_backend = backend;
            break;
        default:
            g_b2nd_matmul_backend = B2_MATMUL_BACKEND_AUTO;
            break;
    }
}

int b2nd_get_matmul_backend(void) {
    return g_b2nd_matmul_backend;
}

int b2nd_get_selected_matmul_backend(void) {
    if (g_b2nd_matmul_backend == B2_MATMUL_BACKEND_ACCELERATE && !b2nd_has_accelerate()) {
        BLOSC_TRACE_INFO("matmul backend fallback: accelerate unavailable, using naive");
        return B2_MATMUL_BACKEND_NAIVE;
    }
    if (g_b2nd_matmul_backend == B2_MATMUL_BACKEND_CBLAS && !b2nd_has_cblas()) {
        BLOSC_TRACE_INFO("matmul backend fallback: cblas unavailable, using naive");
        return B2_MATMUL_BACKEND_NAIVE;
    }
    if (g_b2nd_matmul_backend == B2_MATMUL_BACKEND_AUTO) {
        if (b2nd_has_accelerate()) {
            return B2_MATMUL_BACKEND_ACCELERATE;
        }
        if (b2nd_has_cblas()) {
            return B2_MATMUL_BACKEND_CBLAS;
        }
        BLOSC_TRACE_INFO("matmul backend fallback: auto found no accelerate/cblas backend, using naive");
        return B2_MATMUL_BACKEND_NAIVE;
    }
    return g_b2nd_matmul_backend;
}

const char *b2nd_get_loaded_cblas_path(void) {
    if (!b2nd_has_cblas()) {
        return NULL;
    }
    return g_b2nd_cblas_path;
}

const char *b2nd_get_matmul_backend_name(void) {
    switch (g_b2nd_matmul_backend) {
        case B2_MATMUL_BACKEND_NAIVE:
            return "naive";
        case B2_MATMUL_BACKEND_ACCELERATE:
            return "accelerate";
        case B2_MATMUL_BACKEND_CBLAS:
            return "cblas";
        case B2_MATMUL_BACKEND_AUTO:
        default:
            return "auto";
    }
}

const char *b2nd_get_selected_matmul_backend_name(void) {
    switch (b2nd_get_selected_matmul_backend()) {
        case B2_MATMUL_BACKEND_ACCELERATE:
            return "accelerate";
        case B2_MATMUL_BACKEND_CBLAS:
            return "cblas";
        case B2_MATMUL_BACKEND_NAIVE:
        default:
            return "naive";
    }
}

#if defined(__APPLE__)
#include <Accelerate/Accelerate.h>

int b2nd_gemm_accelerate_f32(const float *A, const float *B, float *C, int M, int K, int N) {
    cblas_sgemm(CblasRowMajor, CblasNoTrans, CblasNoTrans, M, N, K, 1.0f, A, K, B, N, 1.0f, C, N);
    return 0;
}

int b2nd_gemm_accelerate_f64(const double *A, const double *B, double *C, int M, int K, int N) {
    cblas_dgemm(CblasRowMajor, CblasNoTrans, CblasNoTrans, M, N, K, 1.0, A, K, B, N, 1.0, C, N);
    return 0;
}
#else
int b2nd_gemm_accelerate_f32(const float *A, const float *B, float *C, int M, int K, int N) {
    (void)A;
    (void)B;
    (void)C;
    (void)M;
    (void)K;
    (void)N;
    return -1;
}

int b2nd_gemm_accelerate_f64(const double *A, const double *B, double *C, int M, int K, int N) {
    (void)A;
    (void)B;
    (void)C;
    (void)M;
    (void)K;
    (void)N;
    return -1;
}
#endif

int b2nd_gemm_cblas_f32(const float *A, const float *B, float *C, int M, int K, int N) {
    if (!b2nd_has_cblas()) {
        return -1;
    }
    g_b2nd_cblas_sgemm(
        B2_CBLAS_ROW_MAJOR, B2_CBLAS_NO_TRANS, B2_CBLAS_NO_TRANS,
        M, N, K, 1.0f, A, K, B, N, 1.0f, C, N
    );
    return 0;
}

int b2nd_gemm_cblas_f64(const double *A, const double *B, double *C, int M, int K, int N) {
    if (!b2nd_has_cblas()) {
        return -1;
    }
    g_b2nd_cblas_dgemm(
        B2_CBLAS_ROW_MAJOR, B2_CBLAS_NO_TRANS, B2_CBLAS_NO_TRANS,
        M, N, K, 1.0, A, K, B, N, 1.0, C, N
    );
    return 0;
}

#include "b2nd-blas.h"

int b2nd_blas_admit(int backend, int allowance, size_t *workers) {
    if (backend == B2_MATMUL_BACKEND_ACCELERATE) {
#if defined(__APPLE__)
        static pthread_once_t once = PTHREAD_ONCE_INIT;
        pthread_once(&once,load_accelerate_controls);
#endif
        if (!g_accelerate_set_threads || !g_accelerate_get_threads)
            return B2_MATMUL_BACKEND_NAIVE;
    } else if (backend == B2_MATMUL_BACKEND_CBLAS) {
        if (!g_sgemv || !g_dgemv) return B2_MATMUL_BACKEND_NAIVE;
        if (!g_blas_isolated && !g_mkl_local_threads) {
            int (*get_threads)(void) = g_openblas_threads;
            /* shortcut: providers without a thread-local limit run one tile job;
             * add their local API before allowing nested BLAS parallelism. */
            if (!get_threads || get_threads() < 1 || get_threads() > allowance)
                return B2_MATMUL_BACKEND_NAIVE;
            *workers = 1;
        }
    }
    return backend;
}

int b2nd_blas_thread_enter(int backend) {
    if (backend == B2_MATMUL_BACKEND_ACCELERATE) {
        int previous = (int)g_accelerate_get_threads();
        return g_accelerate_set_threads(1) == 0 ? previous : -1;
    }
    if (backend == B2_MATMUL_BACKEND_CBLAS) {
        if (g_mkl_local_threads) return g_mkl_local_threads(1);
    }
    return 0;
}

void b2nd_blas_thread_leave(int backend, int previous) {
    if (previous < 0) return;
    if (backend == B2_MATMUL_BACKEND_ACCELERATE) {
        g_accelerate_set_threads((unsigned)previous);
    } else if (backend == B2_MATMUL_BACKEND_CBLAS) {
        if (g_mkl_local_threads) g_mkl_local_threads(previous);
    }
}

void b2nd_blas_gemv_views(int backend, int width, int rows, int cols,
                          const void *matrix, int leading, bool transpose,
                          const void *vector, void *out) {
    int trans = transpose ? B2_CBLAS_TRANS : B2_CBLAS_NO_TRANS;
#if defined(__APPLE__)
    if (backend == B2_MATMUL_BACKEND_ACCELERATE) {
        if (width == 4) cblas_sgemv(CblasRowMajor, (enum CBLAS_TRANSPOSE)trans, rows, cols,
                                  1.0f, matrix, leading, vector, 1, 1.0f, out, 1);
        else cblas_dgemv(CblasRowMajor, (enum CBLAS_TRANSPOSE)trans, rows, cols,
                        1.0, matrix, leading, vector, 1, 1.0, out, 1);
        return;
    }
#else
    (void)backend;
#endif
    if (width == 4) g_sgemv(B2_CBLAS_ROW_MAJOR, trans, rows, cols,
                           1.0f, matrix, leading, vector, 1, 1.0f, out, 1);
    else g_dgemv(B2_CBLAS_ROW_MAJOR, trans, rows, cols,
                 1.0, matrix, leading, vector, 1, 1.0, out, 1);
}

void b2nd_blas_gemm_views(int backend, int width, int m, int k, int n,
                          const void *a, int lda, bool transa,
                          const void *b, int ldb, bool transb, void *c) {
    int ta = transa ? B2_CBLAS_TRANS : B2_CBLAS_NO_TRANS;
    int tb = transb ? B2_CBLAS_TRANS : B2_CBLAS_NO_TRANS;
#if defined(__APPLE__)
    if (backend == B2_MATMUL_BACKEND_ACCELERATE) {
        if (width == 4) cblas_sgemm(CblasRowMajor, (enum CBLAS_TRANSPOSE)ta, (enum CBLAS_TRANSPOSE)tb,
                                  m,n,k,1.0f,a,lda,b,ldb,1.0f,c,n);
        else cblas_dgemm(CblasRowMajor, (enum CBLAS_TRANSPOSE)ta, (enum CBLAS_TRANSPOSE)tb,
                        m,n,k,1.0,a,lda,b,ldb,1.0,c,n);
        return;
    }
#else
    (void)backend;
#endif
    if (width == 4) g_b2nd_cblas_sgemm(B2_CBLAS_ROW_MAJOR,ta,tb,m,n,k,1.0f,a,lda,b,ldb,1.0f,c,n);
    else g_b2nd_cblas_dgemm(B2_CBLAS_ROW_MAJOR,ta,tb,m,n,k,1.0,a,lda,b,ldb,1.0,c,n);
}

void b2nd_blas_multiply(int backend, int width, int m, int k, int n,
                        const void *a, const void *b, void *c) {
    if (m == 1 && n == 1) {
#if defined(__APPLE__)
        if (backend == B2_MATMUL_BACKEND_ACCELERATE) {
            if (width == 4) *(float *)c += cblas_sdot(k, a, 1, b, 1);
            else *(double *)c += cblas_ddot(k, a, 1, b, 1);
            return;
        }
#endif
        if (backend == B2_MATMUL_BACKEND_CBLAS && g_sdot && g_ddot) {
            if (width == 4) *(float *)c += g_sdot(k, a, 1, b, 1);
            else *(double *)c += g_ddot(k, a, 1, b, 1);
            return;
        }
    }
    if (backend != B2_MATMUL_BACKEND_NAIVE) {
        if (n == 1 || m == 1) {
            int rows = n == 1 ? m : k, cols = n == 1 ? k : n;
            const void *matrix = n == 1 ? a : b, *vector = n == 1 ? b : a;
            b2nd_blas_gemv_views(backend,width,rows,cols,matrix,cols,n != 1,vector,c);
        } else if (width == 4) {
            if (backend == B2_MATMUL_BACKEND_ACCELERATE) b2nd_gemm_accelerate_f32(a,b,c,m,k,n);
            else b2nd_gemm_cblas_f32(a,b,c,m,k,n);
        } else {
            if (backend == B2_MATMUL_BACKEND_ACCELERATE) b2nd_gemm_accelerate_f64(a,b,c,m,k,n);
            else b2nd_gemm_cblas_f64(a,b,c,m,k,n);
        }
        return;
    }
#define PORTABLE(T) do { \
    const T *left = a, *right = b; T *out = c; \
    for (int i = 0; i < m; ++i) for (int p = 0; p < k; ++p) { \
        T factor = left[i*k+p]; \
        for (int j = 0; j < n; ++j) out[i*n+j] += factor * right[p*n+j]; \
    } \
} while (0)
    if (width == 4) PORTABLE(float); else PORTABLE(double);
#undef PORTABLE
}

void b2nd_blas_complex(int backend, int width, int m, int k, int n,
                        const void *a, const void *b, void *c) {
    const float one_f[2] = {1, 0};
    const double one_d[2] = {1, 0};
    const void *one = width == 8 ? (const void *)one_f : (const void *)one_d;
#if defined(__APPLE__)
    if (backend == B2_MATMUL_BACKEND_ACCELERATE && width <= 16 && m == 1 && n == 1) {
        if (width == 8) {
            float xy[2];
            cblas_cdotu_sub(k, a, 1, b, 1, xy);
            ((float *)c)[0] += xy[0];
            ((float *)c)[1] += xy[1];
        } else {
            double xy[2];
            cblas_zdotu_sub(k, a, 1, b, 1, xy);
            ((double *)c)[0] += xy[0];
            ((double *)c)[1] += xy[1];
        }
        return;
    }
    if (backend == B2_MATMUL_BACKEND_ACCELERATE && width <= 16) {
        if (width == 8) cblas_cgemm(CblasRowMajor, CblasNoTrans, CblasNoTrans,
                                    m, n, k, one, a, k, b, n, one, c, n);
        else cblas_zgemm(CblasRowMajor, CblasNoTrans, CblasNoTrans,
                         m, n, k, one, a, k, b, n, one, c, n);
        return;
    }
#endif
    if (backend == B2_MATMUL_BACKEND_CBLAS && width <= 16) {
        b2nd_cblas_complex_fn gemm = width == 8 ? g_cgemm : g_zgemm;
        if (gemm) {
            gemm(B2_CBLAS_ROW_MAJOR, B2_CBLAS_NO_TRANS, B2_CBLAS_NO_TRANS,
                 m, n, k, one, a, k, b, n, one, c, n);
            return;
        }
    }
#define COMPLEX_PRODUCT(T) do { \
    const T *left = a, *right = b; T *out = c; \
    for (int i = 0; i < m; ++i) for (int p = 0; p < k; ++p) { \
        T x = left[2*(i*k+p)], y = left[2*(i*k+p)+1]; \
        for (int j = 0; j < n; ++j) { \
            T u = right[2*(p*n+j)], v = right[2*(p*n+j)+1]; \
            out[2*(i*n+j)] += x*u - y*v; \
            out[2*(i*n+j)+1] += x*v + y*u; \
        } \
    } \
} while (0)
    if (width == 8) COMPLEX_PRODUCT(float);
    else if (width == 16) COMPLEX_PRODUCT(double);
    else COMPLEX_PRODUCT(long double);
#undef COMPLEX_PRODUCT
}

int b2nd_blas_threads(int backend) {
    if (backend == B2_MATMUL_BACKEND_CBLAS && !g_blas_isolated &&
        !g_mkl_local_threads) {
        int (*get)(void) = g_openblas_threads;
        return get ? get() : 0;
    }
    return 1;
}

bool b2nd_blas_isolated(void) { return g_blas_isolated; }
