/* Copyright (c) 2026 Blosc Development Team. BSD 3-Clause. */
#include "b2nd_matmul.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef _WIN32
#include <unistd.h>
#endif

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); return 1; } } while (0)

#ifndef _WIN32
static b2nd_array_t *make_array(int64_t rows, int64_t cols, int width, int32_t chunk_row,
                                const char *dtype, const void *data) {
  int64_t shape[2] = {rows, cols};
  int32_t chunks[2] = {chunk_row, chunk_row};
  int32_t blocks[2] = {chunk_row > 1 ? 2 : 1, chunk_row > 1 ? 2 : 1};
  blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
  cp.typesize = width;
  cp.nthreads = 1;
  cp.compcode = BLOSC_BLOSCLZ;
  cp.clevel = 1;
  blosc2_storage storage = BLOSC2_STORAGE_DEFAULTS;
  storage.cparams = &cp;
  storage.contiguous = true;
  b2nd_context_t *ctx = b2nd_create_ctx(&storage, 2, shape, chunks, blocks, dtype,
                                        DTYPE_NUMPY_FORMAT, NULL, 0);
  if (ctx == NULL) return NULL;
  b2nd_array_t *array = NULL;
  int rc = data ? b2nd_from_cbuffer(ctx, &array, data, rows * cols * width)
                : b2nd_zeros(ctx, &array);
  b2nd_free_ctx(ctx);
  return rc < 0 ? NULL : array;
}

static b2nd_array_t *save_and_open(const char *path, const char *alias_path, int alias_kind,
                                   int width, const char *dtype, const void *data) {
  b2nd_array_t *source = make_array(4, 4, width, 2, dtype, data);
  if (source == NULL) return NULL;
  unlink(path);
  unlink(alias_path);
  int rc = b2nd_save(source, (char *)path);
  b2nd_free(source);
  if (rc < 0) return NULL;
  rc = alias_kind == 0 ? link(path, alias_path) : symlink(path, alias_path);
  if (rc != 0) return NULL;
  b2nd_array_t *alias = NULL;
  rc = b2nd_open(alias_path, &alias);
  return rc < 0 ? NULL : alias;
}

static int check_integer_alias(const char *path, const char *alias_path, int alias_kind) {
  int32_t left[16], right[16], output[16], expected[16] = {0};
  for (int i = 0; i < 16; ++i) {
    left[i] = i * 3 - 7;
    right[i] = (i % 5) - 2;
  }
  for (int i = 0; i < 4; ++i) for (int j = 0; j < 4; ++j) {
    int32_t sum = 0;
    for (int k = 0; k < 4; ++k) sum += left[i * 4 + k] * right[k * 4 + j];
    expected[i * 4 + j] = sum;
  }
  b2nd_array_t *left_alias = save_and_open(path, alias_path, alias_kind, 4, "=i4", left);
  CHECK(left_alias != NULL);
  b2nd_array_t *aliased_out = NULL;
  CHECK(b2nd_open(path, &aliased_out) == 0);
  b2nd_array_t *out = make_array(4, 4, 4, 2, "=i4", NULL);
  CHECK(out != NULL);
  b2nd_array_t *rhs = make_array(4, 4, 4, 2, "=i4", right);
  CHECK(rhs != NULL);
  CHECK(b2nd_matmul_integer(left_alias, rhs, aliased_out) == BLOSC2_ERROR_INVALID_PARAM);
  int32_t unchanged[16];
  CHECK(b2nd_to_cbuffer(aliased_out, unchanged, sizeof(unchanged)) == 0);
  CHECK(memcmp(unchanged, left, sizeof(left)) == 0);
  /* The unaliased operation still produces the expected product. */
  b2nd_array_t *left_array = NULL;
  CHECK(b2nd_open(path, &left_array) == 0);
  CHECK(b2nd_matmul_integer(left_array, rhs, out) == 0);
  CHECK(b2nd_to_cbuffer(out, output, sizeof(output)) == 0);
  CHECK(memcmp(output, expected, sizeof(expected)) == 0);
  b2nd_free(left_array);
  b2nd_free(rhs);
  b2nd_free(out);
  b2nd_free(aliased_out);
  b2nd_free(left_alias);
  unlink(alias_path);
  unlink(path);
  return 0;
}

static int check_float_alias(const char *path, const char *alias_path, int alias_kind) {
  float left[16], right[16];
  for (int i = 0; i < 16; ++i) {
    left[i] = (float)(i - 5) * 0.5f;
    right[i] = (float)(i % 7) - 3.0f;
  }
  b2nd_array_t *left_alias = save_and_open(path, alias_path, alias_kind, 4, "=f4", left);
  CHECK(left_alias != NULL);
  b2nd_array_t *out = NULL;
  CHECK(b2nd_open(path, &out) == 0);
  b2nd_array_t *rhs = make_array(4, 4, 4, 2, "=f4", right);
  CHECK(rhs != NULL);
  b2nd_matmul_source left_source = {.array = left_alias};
  b2nd_matmul_source right_source = {.array = rhs};
  CHECK(b2nd_matmul_float(&left_source, &right_source, out, NULL, NULL) ==
        BLOSC2_ERROR_INVALID_PARAM);
  b2nd_matmul_view left_view = {.array = left_alias, .typesize = 4, .ndim = 2,
                                .shape = {4, 4}, .strides = {16, 4}};
  b2nd_matmul_view right_view = {.array = rhs, .typesize = 4, .ndim = 2,
                                 .shape = {4, 4}, .strides = {16, 4}};
  b2nd_matmul_view out_view = {.array = out, .typesize = 4, .ndim = 2,
                               .shape = {4, 4}, .strides = {16, 4}};
  CHECK(b2nd_matmul_float_views(&left_view, &right_view, &out_view, NULL, NULL) ==
        BLOSC2_ERROR_INVALID_PARAM);
  b2nd_contract_spec spec = {.kind = {'f', 'f', 'f'}, .naxes = -1};
  CHECK(b2nd_contract(&left_view, &right_view, &out_view, &spec, NULL, NULL) ==
        BLOSC2_ERROR_INVALID_PARAM);
  b2nd_free(rhs);
  b2nd_free(out);
  b2nd_free(left_alias);
  unlink(alias_path);
  unlink(path);
  return 0;
}
#endif

int main(void) {
  blosc2_init();
#ifndef _WIN32
  const char *path = "test_b2nd_matmul_alias.b2frame";
  const char *hard_link = "test_b2nd_matmul_alias_hard.b2frame";
  const char *sym_link = "test_b2nd_matmul_alias_sym.b2frame";
  CHECK(check_integer_alias(path, hard_link, 0) == 0);
  CHECK(check_integer_alias(path, sym_link, 1) == 0);
  CHECK(check_float_alias(path, hard_link, 0) == 0);
  CHECK(check_float_alias(path, sym_link, 1) == 0);
#endif
  blosc2_destroy();
  puts("standalone matmul alias rejection: passed");
  return 0;
}
