/* Qwen2.5 projection on CPU and Metal. Copyright (c) 2026 Blosc. BSD 3-Clause. */
#include "b2nd-metal.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "Line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
enum { M = 3584, WIDTH = 18944, B = 8, CHUNK = 256, BLOCK = 32 };
static uint16_t w[M*WIDTH], x[B*WIDTH];
static float y[B*M], expected[B*M];
static double reference[B*M], scale[B*M];

static double ms(void) {
  struct timespec t;
  CHECK(clock_gettime(CLOCK_MONOTONIC, &t) == 0);
  return t.tv_sec*1000. + t.tv_nsec*1e-6;
}

static double median(double *a, int n) {
  for (int i = 1; i < n; ++i) {
    double v = a[i];
    int j = i;
    while (j > 0 && a[j-1] > v) { a[j] = a[j-1]; --j; }
    a[j] = v;
  }
  return (a[(n-1)/2] + a[n/2]) * 0.5;
}

static void inputs(const char *path, int k) {
  FILE *fp = fopen(path, "rb");
  CHECK(fp && !fseek(fp, 0, SEEK_END) && ftell(fp) == 2L*M*WIDTH);
  for (int i = 0; i < M; ++i) {
    CHECK(fseek(fp, 2L*i*WIDTH, SEEK_SET) == 0);
    CHECK(fread(w+i*k, 2, k, fp) == (size_t)k);
  }
  fclose(fp);
  uint32_t s = 42;
  for (int j = 0; j < B*k; ++j) {
    s = s * 1664525u + 1013904223u;
    x[j] = b2nd_float_to_bf16((float)((s >> 8)/8388608.0 - 1.0));
  }
  for (int i = 0; i < M; ++i) {
    for (int j = 0; j < B; ++j) {
      double sum = 0, magnitude = 0;
      for (int p = 0; p < k; ++p) {
        double product = (double)b2nd_bf16_to_float(w[i*k+p]) * b2nd_bf16_to_float(x[j*k+p]);
        sum += product;
        magnitude += fabs(product);
      }
      reference[j*M+i] = sum;
      scale[j*M+i] = magnitude;
    }
  }
}

int main(int argc, char **argv) {
  if (argc < 2 || argc > 4) {
    fprintf(stderr, "Usage: %s qwen.bf16 [columns=18944] [trials=6]\n", argv[0]);
    return 2;
  }
  int k = argc > 2 ? atoi(argv[2]) : WIDTH, trials = argc > 3 ? atoi(argv[3]) : 6;
  CHECK(k > 0 && k <= WIDTH && !(k % 8) && trials > 0 && trials <= 100);
  blosc2_init();
  double start = ms();
  CHECK(b2nd_metal_available());
  fprintf(stderr, "Device init %.3f ms, BFDOT %d\n", ms()-start, b2nd_has_bfdot());
  inputs(argv[1], k);
  int64_t shape[] = {M,k};
  int32_t chunks[] = {CHUNK,k}, blocks[] = {BLOCK,k};
  b2nd_array_t *matrix[2] = {0};
  b2nd_metal_weights *prepared[2] = {0};
  for (int packed = 0; packed <= 1; ++packed) {
    blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
    cp.typesize = 2;
    cp.compcode = packed ? BLOSC_BLIZZ : BLOSC_LZ4;
    cp.clevel = packed;
    cp.nthreads = 12;
    cp.splitmode = BLOSC_NEVER_SPLIT;
    memset(cp.filters, 0, sizeof(cp.filters));
    blosc2_storage storage = {.contiguous=true, .cparams=&cp};
    b2nd_context_t *ctx = b2nd_create_ctx(&storage, 2, shape, chunks, blocks,
                                          "<bfloat16", DTYPE_NUMPY_FORMAT, NULL, 0);
    CHECK(ctx && !b2nd_from_cbuffer(ctx, matrix+packed, w, 2LL*M*k));
    b2nd_free_ctx(ctx);
    b2nd_matmul_view weights = {.ndim=2, .typesize=2, .shape={M,k}, .strides={2*k,2},
                                 .array=packed ? matrix[1] : NULL, .data=w, .nbytes=(size_t)M*k*2};
    start = ms();
    CHECK(!b2nd_metal_prepare(&weights, prepared+packed));
    fprintf(stderr, "%s prepare %.3f ms, %zu persistent bytes, %lld chunk bytes\n",
            packed ? "NF12" : "Raw", ms()-start, b2nd_metal_bytes(prepared[packed]),
            (long long)matrix[packed]->sc->cbytes);
  }
  int checked = 0;
  puts("columns,trial,operation,batch,backend,weights,requested,workers,wall_ms,device_ms");
  for (int r = 0; r < trials; ++r) {
    for (int b = 0; b < 5; ++b) {
      int index = r%2 ? 4-b : b;
      bool gemv = index == 0;
      int n = gemv ? 1 : 1 << (index-1);
      b2nd_matmul_view X = {.ndim=2, .typesize=2, .shape={n,k}, .strides={2*k,2}, .data=x, .nbytes=sizeof(x)};
      b2nd_matmul_view W = {.ndim=2, .typesize=2, .shape={k,M}, .strides={2,2*k}};
      b2nd_matmul_view Y = {.ndim=2, .typesize=4, .shape={n,M}, .strides={4*M,4}, .data=y, .nbytes=sizeof(y)};
      if (gemv) {
        X.shape[0] = k; X.shape[1] = 1; X.strides[0] = 2;
        W.shape[0] = M; W.shape[1] = k; W.strides[0] = 2*k; W.strides[1] = 2;
        Y.shape[0] = M; Y.shape[1] = 1; Y.strides[0] = 4;
      }
      for (int pass = 0; pass < 6; ++pass) {
        int id = (pass+r+b+5)%6, packed = id%2;
        bool gpu = id >= 4;
        W.array = matrix[packed];
        b2nd_matmul_options opts = {.nthreads=id < 2 ? 8 : 12, .max_scratch_bytes=192*1024*1024};
        b2nd_metal_report report = {0};
        double wall[120], device[120];
        int warmup = gpu ? 40 : 5, runs = gpu ? 120 : 21;
        for (int t = -warmup; t < runs; ++t) {
          memset(y, 0xff, n*M*sizeof(float));
          start = ms();
          int rc;
          if (gpu) rc = b2nd_metal_project(prepared[packed], !gemv, &X, &Y, &opts, &report);
          else if (gemv) rc = b2nd_gemv_bf16(&W, &X, &Y, &opts, true, &report.bf16);
          else rc = b2nd_matmul_bf16_views(&X, &W, &Y, &opts, B2ND_BF16_AUTO, &report.bf16);
          double elapsed = ms()-start;
          CHECK(!rc && report.used_metal == gpu);
          if (gpu && packed) CHECK(report.bf16.fused_blocks == M/BLOCK);
          if (t >= 0) { wall[t] = elapsed; device[t] = 1000*report.device_seconds; }
          if (r == 0 && gpu && t == -warmup)
            fprintf(stderr, "%s %s B%d first call %.3f ms\n", packed ? "NF12" : "Raw",
                    gemv ? "Wx" : "XWt", n, elapsed);
          if (t == -warmup || t == runs-1) {
            for (int i = 0; i < n*M; ++i) CHECK(fabs(y[i]-reference[i]) <= 1e-6*scale[i]);
          }
          if (gpu) {
            if (n > checked) {
              memcpy(expected+checked*M, y+checked*M, (n-checked)*M*sizeof(float));
              checked = n;
            }
            CHECK(!memcmp(y, expected, n*M*sizeof(float)));
          }
        }
        printf("%d,%d,%s,%d,%s,%s,%d,%zu,%.6f,%.6f\n", k, r+1, gemv ? "Wx" : "XWt", n, gpu ? "Metal" : "CPU",
               packed ? "NF12" : "raw", gpu ? 0 : opts.nthreads, report.bf16.matmul.execution.workers,
               median(wall, runs), median(device, runs));
      }
    }
  }
  for (int i = 0; i < 2; ++i) { b2nd_metal_free(prepared[i]); b2nd_free(matrix[i]); }
  blosc2_destroy();
  return 0;
}
