/* Copyright (c) 2026 Blosc Development Team. BSD 3-Clause. */
#include "b2nd_matmul.h"
#include <stdio.h>
#include <stdlib.h>
#if defined(__linux__) && defined(__GLIBC__)
#include <dlfcn.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"%s:%d: %s\n",__FILE__,__LINE__,#x); return 1; } } while (0)
int main(void) {
  const char *path = getenv("B2ND_TEST_BLAS_LIBRARY");
  if (!path) { puts("OpenBLAS fixture not configured"); return 0; }
  void *shared = dlopen(path,RTLD_NOW|RTLD_LOCAL); CHECK(shared);
  int (*get)(void) = (int (*)(void))dlsym(shared,"openblas_get_num_threads");
  void (*set)(int) = (void (*)(int))dlsym(shared,"openblas_set_num_threads");
  CHECK(get && set);
  set(4); int original = get();
  blosc2_init(); b2nd_clear_cblas_candidates(); CHECK(b2nd_add_cblas_candidate(path) == 0);
  CHECK(b2nd_init_cblas() == 1); b2nd_set_matmul_backend(B2_MATMUL_BACKEND_CBLAS);
  float a[64*64], result[64*64];
  for (int i = 0; i < 64*64; ++i) a[i] = 1;
  b2nd_matmul_view x = {0}, out = {0};
  x.data = a; x.nbytes = sizeof(a); x.ndim = 2; x.typesize = 4;
  x.shape[0] = x.shape[1] = 64; x.strides[0] = 256; x.strides[1] = 4;
  out = x; out.data = result;
  b2nd_matmul_options options = {0}; options.nthreads = 1;
  b2nd_matmul_view_report report;
  CHECK(b2nd_matmul_float_views(&x,&x,&out,&options,&report) == 0);
  CHECK(report.isolated_blas && report.blas_threads == 1 && report.execution.backend == B2_MATMUL_BACKEND_CBLAS);
  CHECK(get() == original);
  for (int i = 0; i < 64*64; ++i) CHECK(result[i] == 64);
  blosc2_destroy(); dlclose(shared);
  puts("private BLAS thread policy: passed"); return 0;
}
#else
int main(void) { puts("Linux OpenBLAS namespace test"); return 0; }
#endif
