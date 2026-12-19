#ifndef B2ND_BLAS_PRIVATE_H
#define B2ND_BLAS_PRIVATE_H
#include "b2nd_matmul.h"

int b2nd_blas_threads(int backend);
bool b2nd_blas_isolated(void);
int b2nd_blas_admit(int backend, int allowance, size_t *workers);
int b2nd_blas_thread_enter(int backend);
void b2nd_blas_thread_leave(int backend, int previous);
void b2nd_blas_multiply(int backend, int width, int m, int k, int n,
                        const void *a, const void *b, void *c);
void b2nd_blas_complex(int backend, int width, int m, int k, int n,
                        const void *a, const void *b, void *c);
void b2nd_multiply_integer(int width, int64_t m, int64_t k, int64_t n,
                           const void *left, const void *right, void *target);
void b2nd_multiply_panel(int backend, char target, int width, int m, int k, int n,
                         const void *a, const void *b, void *c);
void b2nd_blas_gemv_views(int backend, int width, int rows, int cols,
                          const void *matrix, int leading, bool transpose,
                          const void *vector, void *out);
void b2nd_blas_gemm_views(int backend, int width, int m, int k, int n,
                          const void *a, int lda, bool transa,
                          const void *b, int ldb, bool transb, void *c);
#endif
