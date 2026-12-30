/*********************************************************************
  Blosc - Blocked Shuffling and Compression Library

  Copyright (c) 2026  Blosc Development Team <blosc@blosc.org>
  https://blosc.org
  License: BSD 3-Clause (see LICENSE.txt)

  See LICENSE.txt for details about copyright and rights to use.
**********************************************************************/

#ifndef BLOSC2_HAVE_MINIEXPR

#include "b2nd_exec.h"

#include <stdio.h>
#include <string.h>

int b2nd_cast_view(const b2nd_view_t *v, b2nd_exec_dtype_t type, size_t dest,
                   void *dst, size_t capacity, unsigned *cast_flags) {
  (void)v; (void)type; (void)dest; (void)dst; (void)capacity; (void)cast_flags;
  return BLOSC2_ERROR_NOT_FOUND;
}

int b2nd_store_view(const b2nd_view_t *view, b2nd_array_t *array, b2nd_gather_fn read,
                    bool flat_chunks, b2nd_array_t *out, size_t cache_bytes, size_t *decodes,
                    unsigned *cast_flags) {
  (void)view; (void)array; (void)read; (void)flat_chunks; (void)out; (void)cache_bytes; (void)decodes;
  (void)cast_flags;
  return BLOSC2_ERROR_NOT_FOUND;
}

b2nd_exec_status_t b2nd_bind_views(const b2nd_view_t *views, b2nd_array_t *const *arrays, size_t count,
                                    size_t cache_bytes, b2nd_source_t *sources) {
  (void)views; (void)arrays; (void)count; (void)cache_bytes; (void)sources;
  return B2ND_EXEC_ERR_UNSUPPORTED;
}
b2nd_exec_status_t b2nd_project_rows(b2nd_source_t *source, const int64_t *rows, size_t count) {
  (void)source; (void)rows; (void)count;
  return B2ND_EXEC_ERR_UNSUPPORTED;
}
b2nd_exec_status_t b2nd_eval_extended(const b2nd_exec_node_t *nodes, size_t count,
                                      const b2nd_source_t *sources, size_t ninputs,
                                      b2nd_exec_dtype_t result, const void *initial,
                                      void *dst, size_t bytes, unsigned *flags) {
  (void)nodes; (void)count; (void)sources; (void)ninputs; (void)result;
  (void)initial; (void)dst; (void)bytes; (void)flags;
  return B2ND_EXEC_ERR_UNSUPPORTED;
}
b2nd_exec_status_t b2nd_select_extended(const b2nd_exec_node_t *nodes, size_t count,
                                        const b2nd_source_t *sources, size_t ninputs,
                                        const b2nd_source_t *values, b2nd_array_t *out, unsigned *flags) {
  (void)nodes; (void)count; (void)sources; (void)ninputs;
  (void)values; (void)out; (void)flags;
  return B2ND_EXEC_ERR_UNSUPPORTED;
}
b2nd_exec_status_t b2nd_norm(const b2nd_source_t *source, const int8_t *axes, size_t naxes,
                             b2nd_norm_kind_t kind, double p, size_t scratch_bytes,
                             double *out, size_t count) {
  (void)source; (void)axes; (void)naxes; (void)kind; (void)p;
  (void)scratch_bytes; (void)out; (void)count;
  return B2ND_EXEC_ERR_UNSUPPORTED;
}
b2nd_exec_status_t b2nd_bind_text(const b2nd_view_t views[2], b2nd_array_t *const *arrays,
                                   const b2nd_source_t *readers,
                                   b2nd_text_op_t op, size_t cache_bytes, b2nd_source_t *source) {
  (void)views; (void)arrays; (void)readers; (void)op; (void)cache_bytes; (void)source;
  return B2ND_EXEC_ERR_UNSUPPORTED;
}
b2nd_exec_status_t b2nd_bind_partitions(const b2nd_schedule_t *schedule, const b2nd_operand_t *inputs,
                                         size_t count, size_t cache_bytes, b2nd_source_t *source) {
  (void)schedule; (void)inputs; (void)count; (void)cache_bytes; (void)source;
  return B2ND_EXEC_ERR_UNSUPPORTED;
}
void b2nd_release_views(b2nd_source_t *sources, size_t count, size_t *decodes) {
  (void)sources; (void)count; (void)decodes;
}
b2nd_exec_status_t b2nd_pack_float16(const float *src, size_t count, uint16_t *dst, size_t capacity,
                                     unsigned *flags) {
  (void)src; (void)count; (void)dst; (void)capacity; (void)flags;
  return B2ND_EXEC_ERR_UNSUPPORTED;
}
b2nd_exec_status_t b2nd_select(const b2nd_schedule_t *predicate, b2nd_array_t *source,
                               size_t offset, b2nd_exec_dtype_t dtype, b2nd_array_t *values,
                               bool positions, b2nd_array_t *out, int64_t *matched, size_t matched_capacity, size_t budget,
                               b2nd_exec_report_t *report, b2nd_exec_error_t *error) {
  (void)predicate; (void)source; (void)offset; (void)dtype; (void)values; (void)positions;
  (void)out; (void)matched; (void)matched_capacity; (void)budget; (void)report; (void)error;
  return B2ND_EXEC_ERR_UNSUPPORTED;
}
b2nd_exec_status_t b2nd_select_views(const b2nd_schedule_t *predicate, b2nd_array_t *const *arrays,
                                      const b2nd_view_t *views, const b2nd_source_t *readers,
                                      size_t ninputs, const b2nd_segments_t *segments, bool positions,
                                      b2nd_array_t *out, int64_t *matched, size_t matched_capacity,
                                      size_t budget, b2nd_exec_report_t *report, b2nd_exec_error_t *error) {
  (void)predicate; (void)arrays; (void)views; (void)readers; (void)ninputs; (void)segments; (void)positions; (void)out;
  (void)matched; (void)matched_capacity; (void)budget; (void)report; (void)error;
  return B2ND_EXEC_ERR_UNSUPPORTED;
}
b2nd_exec_status_t b2nd_select_fields(const b2nd_schedule_t *predicate, b2nd_array_t *const *sources,
                                      const size_t *offsets, const b2nd_exec_dtype_t *types, size_t ninputs,
                                      b2nd_array_t *values, bool positions, b2nd_array_t *out, int64_t *matched,
                                      size_t matched_capacity, size_t budget, b2nd_exec_report_t *report,
                                      b2nd_exec_error_t *error) {
  (void)predicate; (void)sources; (void)offsets; (void)types; (void)ninputs; (void)values;
  (void)positions; (void)out; (void)matched; (void)matched_capacity; (void)budget; (void)report; (void)error;
  return B2ND_EXEC_ERR_UNSUPPORTED;
}
int b2nd_argsort_rows_by(b2nd_array_t *array, const size_t *offsets, const b2nd_exec_dtype_t *types,
                         size_t nkeys, b2nd_array_t *out, size_t budget) {
  (void)array; (void)offsets; (void)types; (void)nkeys; (void)out; (void)budget;
  return BLOSC2_ERROR_NOT_FOUND;
}

int b2nd_argsort_rows(b2nd_array_t *array, b2nd_exec_dtype_t dtype, b2nd_array_t *out, size_t budget) {
  (void)array; (void)dtype; (void)out; (void)budget;
  return BLOSC2_ERROR_NOT_FOUND;
}

bool b2nd_argsort_extended_available(void) { return false; }

int b2nd_compare_utf8(const b2nd_group_column inputs[2], size_t start, size_t count,
                      b2nd_text_op_t op, uint8_t *out, size_t capacity) {
  (void)inputs; (void)start; (void)count; (void)op; (void)out; (void)capacity;
  return BLOSC2_ERROR_NOT_FOUND;
}

int b2nd_eval_utf8(const b2nd_utf8_eval_t *request, size_t *tiles) {
  (void)request;
  if (tiles) *tiles = 0;
  return BLOSC2_ERROR_NOT_FOUND;
}

int b2nd_index_quantize(void *keys, size_t count, b2nd_exec_dtype_t type, unsigned bits) {
  (void)keys; (void)count; (void)type; (void)bits;
  return BLOSC2_ERROR_NOT_FOUND;
}

int b2nd_mask_positions(const b2nd_span_input *mask, size_t chunks, b2nd_index_result_t *result) {
  (void)mask; (void)chunks;
  if (result) memset(result, 0, sizeof(*result));
  return BLOSC2_ERROR_NOT_FOUND;
}

int b2nd_mark_rows(b2nd_array_t *mask, const int64_t *positions, size_t count) {
  (void)mask; (void)positions; (void)count;
  return BLOSC2_ERROR_NOT_FOUND;
}

int b2nd_index_lookup(const b2nd_index_query_t *query, b2nd_index_result_t *result) {
  (void)query;
  if (result) memset(result, 0, sizeof(*result));
  return BLOSC2_ERROR_NOT_FOUND;
}

void b2nd_index_free(b2nd_index_result_t *result) { (void)result; }

int b2nd_summarize(const b2nd_summary_request_t *request, const b2nd_summary_level_t *levels, size_t nlevels) {
  (void)request; (void)levels; (void)nlevels;
  return BLOSC2_ERROR_NOT_FOUND;
}

int b2nd_summary_candidates(const b2nd_span_input *summaries, b2nd_exec_dtype_t dtype, size_t width,
                            const b2nd_index_range_t *range, uint8_t *mask, size_t capacity) {
  (void)summaries; (void)dtype; (void)width; (void)range; (void)mask; (void)capacity;
  return BLOSC2_ERROR_NOT_FOUND;
}

int b2nd_merge_index_runs(b2nd_array_t *left, b2nd_array_t *left_ids,
                          b2nd_array_t *right, b2nd_array_t *right_ids,
                          b2nd_exec_dtype_t dtype, b2nd_array_t *out, b2nd_array_t *positions) {
  (void)left; (void)left_ids; (void)right; (void)right_ids; (void)dtype; (void)out; (void)positions;
  return BLOSC2_ERROR_NOT_FOUND;
}

int b2nd_order_run(const b2nd_index_run_t *input, int64_t first, int16_t workers,
                   void *keys, int64_t *positions, size_t count) {
  (void)input; (void)first; (void)workers; (void)keys; (void)positions; (void)count;
  return BLOSC2_ERROR_NOT_FOUND;
}

int b2nd_argsort_records(const b2nd_view_t *v, const size_t *offsets, const b2nd_exec_dtype_t *types,
                         size_t nkeys, int64_t *positions, size_t capacity, size_t budget) {
  (void)v; (void)offsets; (void)types; (void)nkeys; (void)positions; (void)capacity; (void)budget;
  return BLOSC2_ERROR_NOT_FOUND;
}

int b2nd_argsort_views(const b2nd_view_t *keys, const uint8_t *descending, size_t nkeys,
                       int64_t *positions, size_t capacity, size_t budget) {
  (void)keys; (void)descending; (void)nkeys; (void)positions; (void)capacity; (void)budget;
  return BLOSC2_ERROR_NOT_FOUND;
}

int b2nd_argsort_indexed(b2nd_array_t *array, b2nd_array_t *const *values, b2nd_array_t *const *indices,
                         size_t nruns, b2nd_exec_dtype_t primary, const size_t *offsets,
                         const b2nd_exec_dtype_t *types, size_t nkeys, const int64_t *subset,
                         size_t count, int64_t *out, size_t capacity, size_t *written, size_t budget) {
  (void)array; (void)values; (void)indices; (void)nruns; (void)primary; (void)offsets;
  (void)types; (void)nkeys; (void)subset; (void)count; (void)out; (void)capacity; (void)written; (void)budget;
  return BLOSC2_ERROR_NOT_FOUND;
}

int b2nd_argsort_subset(b2nd_array_t *array, const size_t *offsets, const b2nd_exec_dtype_t *types,
                        size_t nkeys, const int64_t *subset, size_t count, int64_t *positions,
                        size_t capacity, size_t scratch_budget) {
  (void)subset; (void)count;
  return b2nd_argsort(array, offsets, types, nkeys, positions, capacity, scratch_budget);
}

int b2nd_argsort(b2nd_array_t *array, const size_t *offsets, const b2nd_exec_dtype_t *types,
                 size_t nkeys, int64_t *positions, size_t capacity, size_t scratch_budget) {
  (void)array; (void)offsets; (void)types; (void)nkeys; (void)positions; (void)capacity; (void)scratch_budget;
  return BLOSC2_ERROR_NOT_FOUND;
}

static b2nd_exec_status_t stub_unsupported(b2nd_exec_error_t *error, const char *message) {
  if (error && error->struct_size >= B2ND_EXEC_ERROR_V1_SIZE) {
    size_t sz = error->struct_size;
    b2nd_exec_error_t local = B2ND_EXEC_ERROR_INITIALIZER;
    local.struct_size = sz;
    local.status = B2ND_EXEC_ERR_UNSUPPORTED;
    snprintf(local.message, sizeof(local.message), "%s", message);
    memcpy(error, &local, sz < sizeof(local) ? sz : sizeof(local));
  }
  return B2ND_EXEC_ERR_UNSUPPORTED;
}

bool b2nd_exec_available(void) {
  return false;
}

unsigned b2nd_exec_mean_api(void) {
  return 0;
}

unsigned b2nd_exec_complex_reductions_api(void) {
  return 0;
}

b2nd_exec_status_t b2nd_plan_from_expr(const char *source, const b2nd_exec_input_spec_t *inputs,
                                       size_t ninputs, const b2nd_exec_options_t *exec_opts,
                                       const b2nd_expr_options_t *expr_opts,
                                       b2nd_plan_t **out, b2nd_exec_error_t *error) {
  (void)source;
  (void)inputs;
  (void)ninputs;
  (void)exec_opts;
  (void)expr_opts;
  if (out) {
    *out = NULL;
  }
  return stub_unsupported(error, "C-Blosc2 was built without MiniExpr execution support");
}

b2nd_exec_status_t b2nd_plan_from_graph(const b2nd_exec_graph_t *graph,
                                        const b2nd_exec_options_t *exec_opts,
                                        b2nd_plan_t **out, b2nd_exec_error_t *error) {
  (void)graph;
  (void)exec_opts;
  if (out) {
    *out = NULL;
  }
  return stub_unsupported(error, "C-Blosc2 was built without MiniExpr execution support");
}

b2nd_exec_status_t b2nd_plan_compose(const b2nd_stage_binding_t *stages, size_t nstages,
                                     size_t ninputs, b2nd_plan_t **out,
                                     b2nd_exec_error_t *error) {
  (void)stages;
  (void)nstages;
  (void)ninputs;
  if (out) {
    *out = NULL;
  }
  return stub_unsupported(error, "C-Blosc2 was built without MiniExpr execution support");
}

b2nd_exec_status_t b2nd_plan_describe(const b2nd_plan_t *plan, b2nd_plan_info_t *out) {
  (void)plan;
  (void)out;
  return B2ND_EXEC_ERR_UNSUPPORTED;
}

b2nd_exec_status_t b2nd_plan_describe_stage(const b2nd_plan_t *plan, size_t stage,
                                            b2nd_plan_info_t *out, int *sources,
                                            size_t sources_cap, size_t *ninputs_out,
                                            uint32_t *node_out) {
  (void)plan;
  (void)stage;
  (void)out;
  (void)sources;
  (void)sources_cap;
  if (ninputs_out) {
    *ninputs_out = 0;
  }
  if (node_out) {
    *node_out = UINT32_MAX;
  }
  return B2ND_EXEC_ERR_UNSUPPORTED;
}

void b2nd_plan_free(b2nd_plan_t *plan) {
  (void)plan;
}

b2nd_exec_status_t b2nd_schedule_create(const b2nd_plan_t *plan,
                                        const b2nd_exec_input_meta_t *inputs, size_t ninputs,
                                        const b2nd_schedule_options_t *options,
                                        b2nd_schedule_t **out, b2nd_exec_error_t *error) {
  (void)plan;
  (void)inputs;
  (void)ninputs;
  (void)options;
  if (out) {
    *out = NULL;
  }
  return stub_unsupported(error, "C-Blosc2 was built without MiniExpr execution support");
}

b2nd_exec_status_t b2nd_schedule_describe(const b2nd_schedule_t *schedule,
                                          b2nd_schedule_info_t *out) {
  (void)schedule;
  (void)out;
  return B2ND_EXEC_ERR_UNSUPPORTED;
}

b2nd_exec_status_t b2nd_schedule_describe_stage(const b2nd_schedule_t *schedule,
                                                size_t stage,
                                                b2nd_stage_info_t *info,
                                                b2nd_plan_info_t *plan_out,
                                                b2nd_schedule_info_t *sched_out) {
  (void)schedule;
  (void)stage;
  (void)info;
  (void)plan_out;
  (void)sched_out;
  return B2ND_EXEC_ERR_UNSUPPORTED;
}

b2nd_exec_status_t b2nd_schedule_admit(const b2nd_schedule_t *schedule,
                                       const b2nd_operand_t *inputs, size_t ninputs,
                                       const b2nd_output_t *output, bool *admitted,
                                       b2nd_exec_error_t *error) {
  (void)schedule;
  (void)inputs;
  (void)ninputs;
  (void)output;
  if (admitted) {
    *admitted = false;
  }
  return stub_unsupported(error, "C-Blosc2 was built without MiniExpr execution support");
}

void b2nd_schedule_free(b2nd_schedule_t *schedule) {
  (void)schedule;
}

b2nd_exec_status_t b2nd_execute(const b2nd_schedule_t *schedule,
                                const b2nd_operand_t *inputs, size_t ninputs,
                                const b2nd_output_t *output,
                                const b2nd_run_options_t *options,
                                b2nd_exec_report_t *report, b2nd_exec_error_t *error) {
  (void)schedule;
  (void)inputs;
  (void)ninputs;
  (void)output;
  (void)options;
  (void)report;
  return stub_unsupported(error, "C-Blosc2 was built without MiniExpr execution support");
}

b2nd_exec_status_t b2nd_eval(const char *source, const char *const *names,
                             const b2nd_array_t *const *inputs, size_t ninputs,
                             const b2nd_eval_options_t *options,
                             b2nd_array_t **out, b2nd_exec_error_t *error) {
  (void)source;
  (void)names;
  (void)inputs;
  (void)ninputs;
  (void)options;
  if (out) {
    *out = NULL;
  }
  return stub_unsupported(error, "C-Blosc2 was built without MiniExpr execution support");
}

b2nd_exec_status_t b2nd_eval_into(const char *source, const char *const *names,
                                  const b2nd_operand_t *inputs, size_t ninputs,
                                  const b2nd_eval_options_t *options,
                                  const b2nd_output_t *output,
                                  b2nd_exec_error_t *error) {
  (void)source;
  (void)names;
  (void)inputs;
  (void)ninputs;
  (void)options;
  (void)output;
  return stub_unsupported(error, "C-Blosc2 was built without MiniExpr execution support");
}

#else /* BLOSC2_HAVE_MINIEXPR */

#include "b2nd-exec-stages.h"
#include "b2nd-exec-private.h"
#include "b2nd-private.h"
#include "context.h"
#include "frame.h"
#include "blosc-checked.h"
#include "blosc-parallel.h"
#include "miniexpr.h"
#include "miniexpr_reduce.h"

#undef B2ND_EXEC_OPTIONS_INITIALIZER
#include "b2nd-extended.h"
#include "b2nd-sort.h"
#include "b2nd_exec_kernel.h"
#include "b2nd-f16.h"
#include "b2nd-cast.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

B2ND_STATIC_ASSERT((int)B2ND_EXEC_SUCCESS == (int)ME_SUCCESS, status_success);
B2ND_STATIC_ASSERT((int)B2ND_EXEC_ERR_INVALID_ARG == (int)ME_ERR_INVALID_ARG, status_invalid_arg);
B2ND_STATIC_ASSERT((int)B2ND_EXEC_ERR_UNSUPPORTED == (int)ME_ERR_UNSUPPORTED, status_unsupported);
B2ND_STATIC_ASSERT((int)B2ND_EXEC_ERR_SOURCE == (int)ME_ERR_SOURCE, status_source);
B2ND_STATIC_ASSERT((int)B2ND_EXEC_ERR_SIGNATURE == (int)ME_ERR_SIGNATURE, status_signature);
B2ND_STATIC_ASSERT((int)B2ND_EXEC_ERR_EVAL == (int)ME_ERR_EVAL, status_eval);
B2ND_STATIC_ASSERT((int)B2ND_EXEC_ERR_OOM == (int)ME_ERR_OOM, status_oom);
B2ND_STATIC_ASSERT((int)B2ND_EXEC_POLICY_INTERPRET == (int)ME_EXEC_INTERPRET, policy_interpret);
B2ND_STATIC_ASSERT((int)B2ND_EXEC_POLICY_PREFER_JIT == (int)ME_EXEC_PREFER_JIT, policy_prefer_jit);
B2ND_STATIC_ASSERT((int)B2ND_EXEC_POLICY_REQUIRE_JIT == (int)ME_EXEC_REQUIRE_JIT, policy_require_jit);
B2ND_STATIC_ASSERT((int)B2ND_EXEC_POLICY_AUTO == (int)ME_EXEC_AUTO, policy_auto);
B2ND_STATIC_ASSERT((int)B2ND_COMPILER_DEFAULT == (int)ME_COMPILER_DEFAULT, compiler_default);
B2ND_STATIC_ASSERT((int)B2ND_COMPILER_TCC == (int)ME_COMPILER_TCC, compiler_tcc);
B2ND_STATIC_ASSERT((int)B2ND_COMPILER_CC == (int)ME_COMPILER_CC, compiler_cc);
B2ND_STATIC_ASSERT((int)B2ND_MATH_DEFAULT == (int)ME_MATH_DEFAULT, math_default);
B2ND_STATIC_ASSERT((int)B2ND_MATH_AUTO == (int)ME_MATH_AUTO, math_auto);
B2ND_STATIC_ASSERT((int)B2ND_MATH_SYSTEM == (int)ME_MATH_SYSTEM, math_system);
B2ND_STATIC_ASSERT((int)B2ND_MATH_SLEEF == (int)ME_MATH_SLEEF, math_sleef);
B2ND_STATIC_ASSERT((int)B2ND_MATH_ACCELERATE == (int)ME_MATH_ACCELERATE, math_accelerate);
B2ND_STATIC_ASSERT((int)B2ND_MATH_SCALAR == (int)ME_MATH_SCALAR, math_scalar);
B2ND_STATIC_ASSERT((int)B2ND_FP_MODE_DEFAULT == (int)ME_FP_DEFAULT, fp_mode_default);
B2ND_STATIC_ASSERT((int)B2ND_FP_MODE_STRICT == (int)ME_FP_STRICT, fp_mode_strict);
B2ND_STATIC_ASSERT((int)B2ND_FP_MODE_CONTRACT == (int)ME_FP_CONTRACT, fp_mode_contract);
B2ND_STATIC_ASSERT((int)B2ND_FP_MODE_FAST == (int)ME_FP_FAST, fp_mode_fast);
B2ND_STATIC_ASSERT((int)B2ND_ACCURACY_DEFAULT == (int)ME_ACCURACY_DEFAULT, accuracy_default);
B2ND_STATIC_ASSERT((int)B2ND_ACCURACY_U10 == (int)ME_ACCURACY_U10, accuracy_u10);
B2ND_STATIC_ASSERT((int)B2ND_ACCURACY_U35 == (int)ME_ACCURACY_U35, accuracy_u35);
B2ND_STATIC_ASSERT((int)B2ND_CAST_UNSAFE == (int)ME_CAST_UNSAFE, cast_unsafe);
B2ND_STATIC_ASSERT((int)B2ND_CAST_SAME_KIND == (int)ME_CAST_SAME_KIND, cast_same_kind);
B2ND_STATIC_ASSERT((int)B2ND_CAST_SAFE == (int)ME_CAST_SAFE, cast_safe);
B2ND_STATIC_ASSERT((int)B2ND_CARDINALITY_INFER == (int)ME_CARDINALITY_INFER, cardinality_infer);
B2ND_STATIC_ASSERT((int)B2ND_CARDINALITY_ELEMENTWISE == (int)ME_ELEMENTWISE, cardinality_elementwise);
B2ND_STATIC_ASSERT((int)B2ND_CARDINALITY_BLOCK_SCALAR == (int)ME_BLOCK_SCALAR, cardinality_block_scalar);

#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#endif

struct b2nd_plan_s {
  int32_t refcount;
  bool is_staged;
  b2nd_exec_plan *single;
  b2nd_exec_staged_plan *staged;
  b2nd_plan_t **retained;
  size_t nretained;
};

struct b2nd_schedule_s {
  const b2nd_plan_t *owner;
  bool is_staged;
  bool is_partition;
  bool automatic;
  b2nd_exec_schedule *single;
  b2nd_exec_staged_schedule *staged;
  size_t ninputs;
  b2nd_exec_input_meta inputs[B2ND_EXEC_MAX_INPUTS];
};

static void api_plan_retain(const b2nd_plan_t *plan) {
  if (!plan) {
    return;
  }
  b2nd_plan_t *m = (b2nd_plan_t *)plan;
#if defined(_MSC_VER) && !defined(__clang__)
  _InterlockedIncrement((long volatile *)&m->refcount);
#else
  __atomic_add_fetch(&m->refcount, 1, __ATOMIC_RELAXED);
#endif
}

static b2nd_exec_status_t api_set_error(b2nd_exec_error_t *err,
                                        b2nd_exec_status_t status,
                                        int line, int column,
                                        uint32_t node, size_t stage,
                                        const char *message) {
  if (err && err->struct_size >= B2ND_EXEC_ERROR_V1_SIZE) {
    size_t sz = err->struct_size;
    b2nd_exec_error_t local = B2ND_EXEC_ERROR_INITIALIZER;
    local.struct_size = sz;
    local.status = status;
    local.line = line;
    local.column = column;
    local.node = node;
    local.stage = stage;
    if (message) {
      snprintf(local.message, sizeof(local.message), "%s", message);
    }
    memcpy(err, &local, sz < sizeof(local) ? sz : sizeof(local));
  }
  return status;
}

static void api_clear_error(b2nd_exec_error_t *err) {
  if (err && err->struct_size >= B2ND_EXEC_ERROR_V1_SIZE) {
    api_set_error(err, B2ND_EXEC_SUCCESS, 0, 0, UINT32_MAX, SIZE_MAX, NULL);
  }
}

static b2nd_exec_status_t me_to_api_status(me_status st) {
  switch (st) {
    case ME_SUCCESS: return B2ND_EXEC_SUCCESS;
    case ME_ERR_INVALID_ARG: return B2ND_EXEC_ERR_INVALID_ARG;
    case ME_ERR_UNSUPPORTED: return B2ND_EXEC_ERR_UNSUPPORTED;
    case ME_ERR_SOURCE: return B2ND_EXEC_ERR_SOURCE;
    case ME_ERR_SIGNATURE: return B2ND_EXEC_ERR_SIGNATURE;
    case ME_ERR_EVAL: return B2ND_EXEC_ERR_EVAL;
    case ME_ERR_OOM: return B2ND_EXEC_ERR_OOM;
    default: return B2ND_EXEC_ERR_EVAL;
  }
}

static me_status api_to_me_status(b2nd_exec_status_t st) {
  switch (st) {
    case B2ND_EXEC_SUCCESS: return ME_SUCCESS;
    case B2ND_EXEC_ERR_INVALID_ARG: return ME_ERR_INVALID_ARG;
    case B2ND_EXEC_ERR_UNSUPPORTED: return ME_ERR_UNSUPPORTED;
    case B2ND_EXEC_ERR_SOURCE: return ME_ERR_SOURCE;
    case B2ND_EXEC_ERR_SIGNATURE: return ME_ERR_SIGNATURE;
    case B2ND_EXEC_ERR_EVAL: return ME_ERR_EVAL;
    case B2ND_EXEC_ERR_OOM: return ME_ERR_OOM;
    default: return ME_ERR_EVAL;
  }
}

static b2nd_exec_status_t api_from_me_error(b2nd_exec_error_t *err, me_status st,
                                            const me_error *me_err,
                                            uint32_t node, size_t stage) {
  b2nd_exec_status_t pub = me_to_api_status(st);
  if (pub == B2ND_EXEC_SUCCESS) {
    api_clear_error(err);
    return B2ND_EXEC_SUCCESS;
  }
  const char *msg = (me_err && me_err->message[0]) ? me_err->message : "Execution error";
  return api_set_error(err, pub, me_err ? me_err->line : 0, me_err ? me_err->column : 0,
                       node, stage, msg);
}

static bool api_to_me_dtype(b2nd_exec_dtype_t dtype, me_dtype *out) {
  if ((int)dtype < (int)B2ND_DTYPE_AUTO || (int)dtype > (int)B2ND_DTYPE_BYTES) {
    return false;
  }
  *out = (me_dtype)dtype;
  return true;
}

static b2nd_exec_dtype_t me_to_api_dtype(me_dtype dtype) {
  if ((int)dtype < (int)ME_AUTO || (int)dtype > (int)ME_BYTES) {
    return B2ND_DTYPE_AUTO;
  }
  return (b2nd_exec_dtype_t)dtype;
}

typedef struct {
  b2nd_view_t view;
  b2nd_field_reader_t *reader;
  size_t items, record, unit, chunk_bytes;
  b2nd_array_t *sparse;
  uint8_t *block;
  size_t first, end, decodes;
  bool swap, half, linear;
} bound_view;

/* Candidate rows are visited in order. Retain the last partial block across tiles. */
static int read_records(bound_view *b, const size_t *indices, size_t count, uint8_t *dst, size_t bytes) {
  if (!b->sparse) return b2nd_field_reader_read(b->reader, indices, count, dst, bytes);
  b2nd_array_t *a = b->sparse;
  size_t chunk = (size_t)a->chunkshape[0], block = (size_t)a->blockshape[0], width = b->view.itemsize;
  for (size_t i = 0; i < count; i++) {
    size_t pos = indices[i];
    if (pos >= (uint64_t)a->nitems) return BLOSC2_ERROR_INVALID_INDEX;
    if (pos < b->first || pos >= b->end) {
      size_t first = pos - pos % chunk % block;
      size_t n = chunk - first % chunk;
      if (n > block) n = block;
      if (n > (size_t)a->nitems - first) n = (size_t)a->nitems - first;
      int64_t lo = (int64_t)first, stop = (int64_t)(first + n), length = (int64_t)n;
      int rc = b2nd_get_slice_cbuffer(a, &lo, &stop, b->block, &length, (int64_t)b->chunk_bytes);
      if (rc < 0) return rc;
      b->first = first;
      b->end = first + n;
      b->decodes++;
    }
    memcpy(dst + i*width, b->block + (pos - b->first)*b->record + b->view.offset % b->record, width);
  }
  return 0;
}

static b2nd_exec_status_t read_bound_view(void *context, const size_t *indices, size_t count,
                                          void *dst, size_t capacity, b2nd_exec_error_t *error) {
  (void)error;
  bound_view *b = context;
  const b2nd_view_t *v = &b->view;
  size_t w = v->itemsize;
  if ((count && (!indices || !dst)) || count > capacity / (b->half ? sizeof(float) : w))
    return B2ND_EXEC_ERR_INVALID_ARG;
  uint8_t *bytes = dst;
  bool stored = b->reader || b->sparse;
  if (stored && b->linear) {
    if (read_records(b, indices, count, bytes, capacity) < 0) return B2ND_EXEC_ERR_SOURCE;
  } else {
    for (size_t start = 0; start < count;) {
      size_t mapped[256], n = count - start;
      if (n > 256) n = 256;
      for (size_t i = 0; i < n; i++) {
        size_t pos = indices[start+i];
        uint64_t off = v->offset;
        if (pos >= b->items) return B2ND_EXEC_ERR_INVALID_ARG;
        for (size_t d = v->ndim; d-- > 0;) {
          size_t coord = d ? pos % (size_t)v->shape[d] : pos;
          if (d) pos /= (size_t)v->shape[d];
          /* Both endpoints were checked when binding the view. */
          off += coord * (uint64_t)v->strides[d];
        }
        if (stored) mapped[i] = (size_t)(off / b->record);
        else memcpy(bytes + (start+i)*w, (const uint8_t *)v->base + (size_t)off, w);
      }
      if (stored && read_records(b, mapped, n, bytes + start*w, n*w) < 0)
        return B2ND_EXEC_ERR_SOURCE;
      start += n;
    }
  }
  if (b->swap) {
    for (size_t i = 0; i < count*w; i += b->unit) {
      for (size_t j = 0; j < b->unit/2; j++) {
        uint8_t tmp = bytes[i+j];
        bytes[i+j] = bytes[i+b->unit-1-j];
        bytes[i+b->unit-1-j] = tmp;
      }
    }
  }
  if (b->half) {
    /* Expand backwards in the destination tile. */
    for (size_t i = count; i-- > 0;) {
      uint16_t bits;
      memcpy(&bits, bytes + 2*i, sizeof(bits));
      float f = b2nd_widen_half(bits);
      memcpy(bytes + 4*i, &f, sizeof(f));
    }
  }
  return B2ND_EXEC_SUCCESS;
}

typedef struct {
  b2nd_source_t inputs[2];
  bool borrowed[2];
  b2nd_text_op_t op;
  size_t unit;
} text_source;

static size_t text_size(const uint8_t *s, size_t n, size_t unit) {
  static const uint8_t zero[4] = {0};
  while (n && !memcmp(s + n - unit, zero, unit)) n -= unit;
  return n;
}

bool b2nd_text_matches(int op, size_t unit, const uint8_t *a, size_t na, const uint8_t *b, size_t nb) {
  if (op == B2ND_TEXT_STARTSWITH) return na >= nb && !memcmp(a, b, nb);
  if (op == B2ND_TEXT_ENDSWITH) return na >= nb && !memcmp(a + na - nb, b, nb);
  if (op == B2ND_TEXT_CONTAINS) {
    if (na < nb) return false;
    for (size_t i = 0; i <= na - nb; i += unit) if (!memcmp(a + i, b, nb)) return true;
    return false;
  }
  size_t n = na < nb ? na : nb;
  int cmp = memcmp(a, b, n);
  if (cmp && unit == 4 && op != B2ND_TEXT_EQ && op != B2ND_TEXT_NE) {
    /* Compare code points, even when the record field is unaligned. */
    for (size_t i = 0; i < n; i += 4) {
      uint32_t x, y;
      memcpy(&x, a+i, 4);
      memcpy(&y, b+i, 4);
      if (x != y) { cmp = x < y ? -1 : 1; break; }
    }
  }
  if (!cmp) cmp = (na > nb) - (na < nb);
  switch (op) {
    case B2ND_TEXT_EQ: return cmp == 0;
    case B2ND_TEXT_NE: return cmp != 0;
    case B2ND_TEXT_LT: return cmp < 0;
    case B2ND_TEXT_LE: return cmp <= 0;
    case B2ND_TEXT_GT: return cmp > 0;
    default: return cmp >= 0;
  }
}

static b2nd_exec_status_t read_text(void *context, const size_t *indices, size_t count,
                                    void *dst, size_t capacity, b2nd_exec_error_t *error) {
  if ((count && (!indices || !dst)) || count > capacity) return B2ND_EXEC_ERR_INVALID_ARG;
  const text_source *src = context;
  const b2nd_source_t *a = src->inputs, *b = a+1;
  size_t width = a->itemsize + b->itemsize;
  /* A predicate tile of booleans can refer to very wide records. */
  uint8_t local[8192], *buf = width <= sizeof(local) ? local : malloc(width);
  if (!buf) return B2ND_EXEC_ERR_OOM;
  size_t batch = width <= sizeof(local) ? sizeof(local) / width : 1;
  b2nd_exec_status_t rc = B2ND_EXEC_SUCCESS;
  for (size_t i = 0; i < count;) {
    size_t n = count - i < batch ? count - i : batch;
    uint8_t *right = buf + n*a->itemsize;
    rc = a->read(a->context, indices+i, n, buf, n*a->itemsize, error);
    if (rc) break;
    rc = b->read(b->context, indices+i, n, right, n*b->itemsize, error);
    if (rc) break;
    for (size_t j = 0; j < n; j++) {
      const uint8_t *x = buf + j*a->itemsize, *y = right + j*b->itemsize;
      ((uint8_t *)dst)[i+j] = b2nd_text_matches(src->op, src->unit, x, text_size(x, a->itemsize, src->unit),
                                                 y, text_size(y, b->itemsize, src->unit));
    }
    i += n;
  }
  if (buf != local) free(buf);
  return rc;
}

static b2nd_exec_status_t bind_views(const b2nd_view_t *views, b2nd_array_t *const *arrays, size_t count,
                                     size_t cache_bytes, b2nd_source_t *sources,
                                     const b2nd_source_t *borrowed, size_t nborrowed, bool sparse);

b2nd_exec_status_t b2nd_bind_text(const b2nd_view_t views[2], b2nd_array_t *const *arrays,
                                   const b2nd_source_t *readers,
                                   b2nd_text_op_t op, size_t cache_bytes, b2nd_source_t *source) {
  if (!views || !source || (unsigned)op > B2ND_TEXT_CONTAINS) return B2ND_EXEC_ERR_INVALID_ARG;
  b2nd_view_t v[2] = {views[0], views[1]};
  for (size_t i = 0; readers && i < 2; i++) {
    if (!readers[i].read) continue;
    v[i] = (b2nd_view_t){.dtype=readers[i].dtype, .itemsize=readers[i].itemsize, .ndim=readers[i].ndim};
    memcpy(v[i].shape, readers[i].shape, sizeof(v[i].shape));
  }
  if (v[0].dtype != v[1].dtype ||
      (v[0].dtype != B2ND_DTYPE_BYTES && v[0].dtype != B2ND_DTYPE_STRING) ||
      v[0].itemsize > SIZE_MAX - v[1].itemsize) return B2ND_EXEC_ERR_INVALID_ARG;
  size_t unit = v[0].dtype == B2ND_DTYPE_STRING ? 4 : 1;
  size_t rank = v[0].ndim > v[1].ndim ? v[0].ndim : v[1].ndim;
  if (rank > B2ND_EXEC_MAX_RANK) return B2ND_EXEC_ERR_INVALID_ARG;
  for (size_t i = 0; i < 2; i++) {
    if (!v[i].itemsize || v[i].itemsize % unit || v[i].byte_order) return B2ND_EXEC_ERR_INVALID_ARG;
    v[i].dtype = B2ND_DTYPE_BYTES;
    size_t shift = rank - v[i].ndim;
    for (size_t d = rank; d-- > 0;) {
      v[i].shape[d] = d < shift ? 1 : v[i].shape[d - shift];
      v[i].strides[d] = v[i].shape[d] == 1 ? 0 : v[i].strides[d - shift];
    }
    v[i].ndim = rank;
  }
  for (size_t d = 0; d < rank; ++d) {
    if (v[0].shape[d] == 1) v[0].shape[d] = v[1].shape[d];
    if (v[1].shape[d] == 1) v[1].shape[d] = v[0].shape[d];
    if (v[0].shape[d] < 0 || v[0].shape[d] != v[1].shape[d]) return B2ND_EXEC_ERR_INVALID_ARG;
  }
  for (size_t i = 0; readers && i < 2; i++) {
    if (readers[i].read && (readers[i].ndim != rank ||
        memcmp(readers[i].shape, v[i].shape, rank * sizeof(int64_t)))) return B2ND_EXEC_ERR_INVALID_ARG;
  }
  text_source *src = calloc(1, sizeof(*src));
  if (!src) return B2ND_EXEC_ERR_OOM;
  src->op = op;
  src->unit = unit;
  size_t nreaders = readers ? 2 : 0;
  b2nd_exec_status_t rc = bind_views(v, arrays, 2, cache_bytes, src->inputs, readers, nreaders, false);
  if (rc) { free(src); return rc; }
  for (size_t i = 0; i < nreaders; i++) {
    if (!readers[i].read) continue;
    src->inputs[i] = readers[i];
    src->borrowed[i] = true;
  }
  *source = (b2nd_source_t){.dtype=B2ND_DTYPE_BOOL, .itemsize=1, .ndim=rank, .context=src, .read=read_text};
  memcpy(source->shape, v[0].shape, rank * sizeof(int64_t));
  return B2ND_EXEC_SUCCESS;
}

typedef struct {
  b2nd_schedule_t schedule;
  b2nd_exec_partition_layout part;
  b2nd_schedule_info_t info;
  size_t tile[B2ND_EXEC_MAX_RANK];
  size_t start, count, decodes;
  uint8_t *buffer;
  b2nd_operand_t inputs[];
} partition_source;

/* A full suffix of trailing axes makes each window contiguous in C order.
 * Only the selection changes. The kernel still sees its authored groups. */
static b2nd_exec_status_t fill_partition_window(partition_source *src, size_t index,
                                               b2nd_exec_error_t *error) {
  b2nd_exec_partition_spec spec = {.struct_size=sizeof(spec), .ndim=src->part.ndim, .has_selection=true};
  spec.independent_rows = src->part.independent_rows;
  b2nd_output_t out = B2ND_OUTPUT_INITIALIZER;
  out.kind = B2ND_OUTPUT_VIEW;
  out.as.view = (b2nd_output_view_t){.base=src->buffer};
  size_t start = 0, stride = 1, items = 1, width = src->info.output_itemsize;
  for (size_t d = spec.ndim; d-- > 0;) {
    size_t size = (size_t)src->info.output_shape[d];
    size_t base = (index / stride % size) / src->tile[d] * src->tile[d];
    size_t n = src->tile[d] < size - base ? src->tile[d] : size - base;
    int64_t step = src->part.sel_step[d];
    int64_t first = step > 0 ? src->part.sel_start[d] : src->part.sel_stop[d] - 1;
    first += (int64_t)base * step;
    int64_t last = first + (int64_t)(n - 1) * step;
    spec.domain[d] = src->part.domain[d];
    spec.partitions[d] = src->part.partitions[d];
    spec.chunk_shape[d] = src->part.chunk_shape[d];
    spec.sel_start[d] = step > 0 ? first : last;
    spec.sel_stop[d] = 1 + (step > 0 ? last : first);
    spec.sel_step[d] = step;
    start += base * stride;
    stride *= size;
    out.as.view.strides[d] = (int64_t)(items * width);
    items *= n;
  }
  out.as.view.capacity = items * width;
  b2nd_schedule_t *s = &src->schedule;
  me_error err = {0};
  me_status st = b2nd_exec_specialize_partitions(s->owner->single, s->inputs, s->ninputs, &spec,
                                                  SIZE_MAX, &s->single, &err);
  if (st != ME_SUCCESS) return api_from_me_error(error, st, &err, UINT32_MAX, SIZE_MAX);
  b2nd_exec_report_t report = B2ND_EXEC_REPORT_INITIALIZER;
  src->count = 0;
  b2nd_exec_status_t rc = b2nd_execute(s, src->inputs, s->ninputs, &out, NULL, &report, error);
  b2nd_exec_schedule_free(s->single);
  s->single = NULL;
  if (rc) return rc;
  src->decodes += report.decodes;
  src->start = start;
  src->count = items;
  return B2ND_EXEC_SUCCESS;
}

static b2nd_exec_status_t read_partitions(void *context, const size_t *indices, size_t count,
                                          void *dst, size_t capacity, b2nd_exec_error_t *error) {
  partition_source *src = context;
  size_t width = src->info.output_itemsize;
  if ((count && (!indices || !dst)) || count > capacity / width) return B2ND_EXEC_ERR_INVALID_ARG;
  for (size_t i = 0; i < count;) {
    size_t index = indices[i];
    if (index >= src->info.output_items) return B2ND_EXEC_ERR_INVALID_ARG;
    if (index < src->start || index - src->start >= src->count) {
      b2nd_exec_status_t rc = fill_partition_window(src, index, error);
      if (rc) return rc;
    }
    size_t offset = index - src->start, n = 1;
    while (n < count - i && n < src->count - offset && indices[i+n] == index+n) ++n;
    memcpy((uint8_t *)dst + i * width, src->buffer + offset * width, n * width);
    i += n;
  }
  return B2ND_EXEC_SUCCESS;
}

b2nd_exec_status_t b2nd_bind_partitions(const b2nd_schedule_t *schedule, const b2nd_operand_t *inputs,
                                         size_t count, size_t cache_bytes, b2nd_source_t *source) {
  if (!source || !schedule || !schedule->is_partition || count != schedule->ninputs ||
      (count && !inputs) || cache_bytes > (size_t)INT64_MAX) return B2ND_EXEC_ERR_INVALID_ARG;
  bool admitted = false;
  b2nd_exec_status_t rc = b2nd_schedule_admit(schedule, inputs, count, NULL, &admitted, NULL);
  if (rc) return rc;
  if (!admitted) return B2ND_EXEC_ERR_UNSUPPORTED;
  b2nd_schedule_info_t info = B2ND_SCHEDULE_INFO_INITIALIZER;
  rc = b2nd_schedule_describe(schedule, &info);
  if (rc) return rc;
  if (info.output_items && cache_bytes < info.output_itemsize) return B2ND_EXEC_ERR_UNSUPPORTED;
  partition_source *src = calloc(1, sizeof(*src) + count * sizeof(*inputs));
  if (!src) return B2ND_EXEC_ERR_OOM;
  src->info = info;
  src->schedule = *schedule;
  src->schedule.single = NULL;
  if (count) memcpy(src->inputs, inputs, count * sizeof(*inputs));
  b2nd_exec_schedule_partitions(schedule->single, &src->part);
  size_t bytes = info.output_items ? info.output_itemsize : 0;
  bool suffix = true;
  for (size_t d = info.output_ndim; bytes && d-- > 0;) {
    size_t n = (size_t)info.output_shape[d], room = cache_bytes / bytes;
    src->tile[d] = !suffix ? 1 : n < room ? n : room;
    suffix = suffix && n <= room;
    bytes *= src->tile[d];
  }
  if (bytes && !(src->buffer = malloc(bytes))) { free(src); return B2ND_EXEC_ERR_OOM; }
  api_plan_retain(schedule->owner);
  *source = (b2nd_source_t){.dtype=info.output_dtype, .itemsize=info.output_itemsize, .ndim=info.output_ndim,
                            .context=src, .read=read_partitions};
  memcpy(source->shape, info.output_shape, sizeof(source->shape));
  return B2ND_EXEC_SUCCESS;
}

typedef struct {
  b2nd_source_t input;
  const int64_t *rows;
  size_t items, width;
} row_projection;

static b2nd_exec_status_t read_rows(void *context, const size_t *indices, size_t count,
                                    void *dst, size_t capacity, b2nd_exec_error_t *error) {
  const row_projection *p = context;
  size_t w = p->input.itemsize;
  if ((count && (!indices || !dst)) || count > capacity / w) return B2ND_EXEC_ERR_INVALID_ARG;
  for (size_t start = 0; start < count;) {
    size_t mapped[256], n = count - start;
    if (n > 256) n = 256;
    for (size_t i = 0; i < n; i++) {
      size_t pos = indices[start+i];
      if (pos >= p->items) return B2ND_EXEC_ERR_INVALID_ARG;
      mapped[i] = (size_t)p->rows[pos / p->width] * p->width + pos % p->width;
    }
    b2nd_exec_status_t rc = p->input.read(p->input.context, mapped, n, (uint8_t *)dst + start*w, n*w, error);
    if (rc) return rc;
    start += n;
  }
  return B2ND_EXEC_SUCCESS;
}

b2nd_exec_status_t b2nd_project_rows(b2nd_source_t *s, const int64_t *rows, size_t count) {
  if (!s || !s->read || s->read == read_rows || !s->itemsize || !s->ndim ||
      s->ndim > B2ND_EXEC_MAX_RANK || (count && !rows) || count > SIZE_MAX / sizeof(*rows))
    return B2ND_EXEC_ERR_INVALID_ARG;
  size_t width = 1, items;
  for (size_t i = 1; i < s->ndim; i++) {
    if (s->shape[i] < 0 || (uint64_t)s->shape[i] > SIZE_MAX ||
        !blosc2_checked_mul_size(width, (size_t)s->shape[i], &width)) return B2ND_EXEC_ERR_INVALID_ARG;
  }
  if (s->shape[0] < 0 || (width && (uint64_t)s->shape[0] > SIZE_MAX / width) ||
      !blosc2_checked_mul_size(width, count, &items)) return B2ND_EXEC_ERR_INVALID_ARG;
  for (size_t i = 0; i < count; i++)
    if (rows[i] < 0 || rows[i] >= s->shape[0]) return B2ND_EXEC_ERR_INVALID_ARG;
  row_projection *p = malloc(sizeof(*p));
  if (!p) return B2ND_EXEC_ERR_OOM;
  *p = (row_projection){*s, rows, items, width};
  s->shape[0] = (int64_t)count;
  s->context = p;
  s->read = read_rows;
  return B2ND_EXEC_SUCCESS;
}

void b2nd_release_views(b2nd_source_t *sources, size_t count, size_t *decodes) {
  if (!sources) return;
  for (size_t i = 0; i < count; i++) {
    if (sources[i].read == read_rows) {
      row_projection *p = sources[i].context;
      sources[i] = p->input;
      free(p);
    }
    if (sources[i].read == read_partitions) {
      partition_source *src = sources[i].context;
      if (decodes) decodes[i] = src->decodes;
      b2nd_plan_free((b2nd_plan_t *)src->schedule.owner);
      free(src->buffer);
      free(src);
      sources[i] = (b2nd_source_t){0};
      continue;
    }
    if (sources[i].read == read_text) {
      text_source *text = sources[i].context;
      size_t stats[2] = {0};
      for (size_t k = 0; k < 2; k++) if (text->borrowed[k]) text->inputs[k].read = NULL;
      b2nd_release_views(text->inputs, 2, stats);
      if (decodes) decodes[i] = stats[0] + stats[1];
      free(text);
      sources[i] = (b2nd_source_t){0};
      continue;
    }
    bound_view *b = sources[i].context;
    if (!b || sources[i].read != read_bound_view) continue;
    if (decodes) decodes[i] = b->decodes + b2nd_field_reader_decodes(b->reader);
    free(b->block);
    b2nd_field_reader_free(b->reader);
    free(b);
    sources[i] = (b2nd_source_t){0};
  }
}

static bool bound_layout(bound_view *b, b2nd_array_t *array) {
  const b2nd_view_t *v = &b->view;
  char kind = 0;
  size_t width = b2nd_storage_width(v->dtype, &kind);
  uint64_t capacity = v->capacity;
  if (v->dtype == B2ND_DTYPE_BYTES && !v->byte_order) width = v->itemsize;
  b->half = v->dtype == B2ND_DTYPE_FLOAT32 && v->itemsize == 2;
  if (!width || (!b->half && v->itemsize != width) || v->ndim > B2ND_EXEC_MAX_RANK ||
      (unsigned)v->byte_order > B2ND_BYTE_ORDER_BIG) return false;
  uint16_t one = 1;
  b->swap = v->byte_order && v->byte_order != (*(uint8_t *)&one ? B2ND_BYTE_ORDER_LITTLE : B2ND_BYTE_ORDER_BIG);
  b->unit = v->itemsize;
  if (kind == 'c') b->unit /= 2;
  if (array) {
    if (!array->sc || array->sc->typesize <= 0 || array->nitems < 0 || (uint64_t)array->nitems > SIZE_MAX)
      return false;
    b->record = (size_t)array->sc->typesize;
    if ((uint64_t)array->nitems > UINT64_MAX / b->record ||
        v->itemsize > b->record - v->offset % b->record) return false;
    capacity = (uint64_t)array->nitems * b->record;
  } else if (capacity && (!v->base || (uintptr_t)v->base > UINTPTR_MAX - capacity)) return false;
  if (v->offset > capacity) return false;
  b->items = 1;
  b->linear = array && v->offset < b->record;
  for (size_t d = v->ndim; d-- > 0;) {
    if (v->shape[d] < 0 || (uint64_t)v->shape[d] > SIZE_MAX ||
        (array && v->strides[d] % (int64_t)b->record)) return false;
    if (b->linear && v->shape[d] > 1 && (v->strides[d] < 0 || (uint64_t)v->strides[d] % b->record ||
        (uint64_t)v->strides[d] / b->record != b->items))
      b->linear = false;
    if (!blosc2_checked_mul_size(b->items, (size_t)v->shape[d], &b->items)) return false;
  }
  if (array) b->linear &= b->items == (size_t)array->nitems;
  if (!b->items) return true;
  uint64_t low = v->offset, high = v->offset;
  for (size_t d = 0; d < v->ndim; d++) {
    uint64_t *edge = v->strides[d] < 0 ? &low : &high;
    if (!view_add64(*edge, v->strides[d], (uint64_t)v->shape[d] - 1, edge)) return false;
  }
  return high <= capacity && v->itemsize <= capacity - high;
}

static size_t view_cache_bytes(const b2nd_array_t *a, bool sparse) {
  if (!a->nitems) return 0;
  if (!sparse || a->ndim != 1) return (size_t)a->sc->chunksize;
  if (a->chunkshape[0] <= 0 || a->blockshape[0] <= 0 || a->sc->typesize <= 0 ||
      a->blockshape[0] > a->sc->chunksize / a->sc->typesize) return SIZE_MAX;
  return (size_t)a->blockshape[0] * a->sc->typesize;
}

static b2nd_exec_status_t bind_views(const b2nd_view_t *views, b2nd_array_t *const *arrays, size_t count,
                                      size_t cache_bytes, b2nd_source_t *sources,
                                      const b2nd_source_t *borrowed, size_t nborrowed, bool sparse) {
  if (!views || !sources || !count || count > B2ND_EXEC_MAX_INPUTS + 1) return B2ND_EXEC_ERR_INVALID_ARG;
  memset(sources, 0, count * sizeof(*sources));
  size_t budget = cache_bytes;
  size_t stored = 0;
  for (size_t i = 0; arrays && i < count; i++) {
    if (i < nborrowed && borrowed[i].read) continue;
    b2nd_array_t *a = arrays[i];
    if (!a || !a->nitems) continue;
    if (!a->sc || a->sc->chunksize <= 0) return B2ND_EXEC_ERR_INVALID_ARG;
    size_t minimum = view_cache_bytes(a, sparse);
    if (minimum == SIZE_MAX || minimum > cache_bytes) {
      if (sparse) return B2ND_EXEC_ERR_UNSUPPORTED;
      /* Retry before allocating any readers, caching one block per vector. */
      return bind_views(views, arrays, count, budget, sources, borrowed, nborrowed, true);
    }
    cache_bytes -= minimum;
    if (minimum == (size_t)a->sc->chunksize) stored++;
  }
  for (size_t i = 0; i < count; i++) {
    if (i < nborrowed && borrowed[i].read) continue;
    b2nd_array_t *a = arrays ? arrays[i] : NULL;
    bound_view *b = calloc(1, sizeof(*b));
    b2nd_exec_status_t status = B2ND_EXEC_ERR_OOM;
    if (b) {
      b->view = views[i];
      sources[i] = (b2nd_source_t){.dtype = b->view.dtype, .itemsize = b->view.itemsize,
                                   .ndim = b->view.ndim, .context = b, .read = read_bound_view};
      status = B2ND_EXEC_ERR_INVALID_ARG;
      if (bound_layout(b, a)) {
        if (b->half) sources[i].itemsize = sizeof(float);
        memcpy(sources[i].shape, b->view.shape, b->view.ndim * sizeof(int64_t));
        if (!a) continue;
        size_t minimum = view_cache_bytes(a, sparse);
        if (minimum && minimum < (size_t)a->sc->chunksize) {
          b->sparse = a;
          b->chunk_bytes = minimum;
          b->block = malloc(minimum);
          if (b->block) continue;
          b2nd_release_views(sources, i+1, NULL);
          return B2ND_EXEC_ERR_OOM;
        }
        size_t share = minimum ? cache_bytes / stored-- : 0;
        int rc = b2nd_field_reader_open(a, b->view.offset % b->record, b->view.itemsize,
                                         minimum + share, &b->reader);
        if (rc == 0) {
          b->chunk_bytes = minimum;
          cache_bytes -= b2nd_field_reader_cache_bytes(b->reader) - minimum;
          continue;
        }
        if (rc == BLOSC2_ERROR_MEMORY_ALLOC) status = B2ND_EXEC_ERR_OOM;
      }
    }
    b2nd_release_views(sources, i+1, NULL);
    return status;
  }
  return B2ND_EXEC_SUCCESS;
}

b2nd_exec_status_t b2nd_bind_views(const b2nd_view_t *views, b2nd_array_t *const *arrays, size_t count,
                                    size_t cache_bytes, b2nd_source_t *sources) {
  return bind_views(views, arrays, count, cache_bytes, sources, NULL, 0, false);
}

static void report_reader(const b2nd_source_t *src, b2nd_exec_report_t *report) {
  if (src->read == read_rows) {
    report_reader(&((const row_projection *)src->context)->input, report);
  } else if (src->read == read_text) {
    const text_source *text = src->context;
    report_reader(text->inputs, report);
    report_reader(text->inputs + 1, report);
  } else if (src->read == read_bound_view) {
    const bound_view *b = src->context;
    if (!b->reader && !b->sparse) return;
    size_t decodes = b->decodes + b2nd_field_reader_decodes(b->reader);
    report->decodes += decodes;
    report->decoded_bytes += decodes * b->chunk_bytes;
    report->decode_bytes += b->sparse ? b->chunk_bytes : b2nd_field_reader_cache_bytes(b->reader);
    report->storage_metadata_bytes += b2nd_field_reader_metadata_bytes(b->reader);
  }
}

b2nd_exec_status_t b2nd_pack_float16(const float *src, size_t count, uint16_t *dst, size_t capacity,
                                     unsigned *flags) {
  if (!flags || (count && (!src || !dst)) || count > capacity/2 || count > SIZE_MAX/4)
    return B2ND_EXEC_ERR_INVALID_ARG;
  for (size_t i = 0; i < count; ++i) dst[i] = b2nd_narrow_half(src[i], flags);
  return B2ND_EXEC_SUCCESS;
}

static bool valid_segments(const b2nd_segments_t *s, size_t count) {
  if (!s->length || s->items > (size_t)INT64_MAX || (s->count && !s->ids)) return false;
  if (!s->count) return count == 0;
  if (!s->items || s->count - 1 > (s->items - 1) / s->length) return false;
  for (size_t i = 0; i < s->count; i++) {
    if (s->ids[i] < 0 || (uint64_t)s->ids[i] > (s->items - 1) / s->length ||
        (i && s->ids[i] <= s->ids[i-1])) return false;
  }
  size_t tail = s->items - (size_t)s->ids[s->count-1] * s->length;
  return count == (s->count-1) * s->length + (tail < s->length ? tail : s->length);
}

static size_t original_index(const b2nd_segments_t *s, size_t i) {
  return (size_t)s->ids[i / s->length] * s->length + i % s->length;
}

typedef struct {
  const b2nd_source_t *input;
  const b2nd_segments_t *segments;
} segment_reader;

static b2nd_exec_status_t read_segments(void *ctx, const size_t *indices, size_t count,
                                        void *dst, size_t bytes, b2nd_exec_error_t *error) {
  const segment_reader *s = ctx;
  const b2nd_source_t *in = s->input;
  if (!in->itemsize || count > bytes / in->itemsize) return B2ND_EXEC_ERR_INVALID_ARG;
  for (size_t start = 0; start < count;) {
    size_t mapped[256], n = count - start;
    if (n > 256) n = 256;
    for (size_t i = 0; i < n; i++) mapped[i] = original_index(s->segments, indices[start+i]);
    b2nd_exec_status_t rc = in->read(in->context, mapped, n, (uint8_t *)dst + start*in->itemsize,
                                     n*in->itemsize, error);
    if (rc) return rc;
    start += n;
  }
  return B2ND_EXEC_SUCCESS;
}

typedef struct {
  const b2nd_segments_t *segments;
  const b2nd_source_t *values;
  b2nd_array_t *output;
  uint8_t *buffer, *tile;
  uint8_t *encoded;
  blosc2_context *encoder;
  int64_t *matched;
  size_t matched_capacity, nmatched;
  size_t width, used, capacity, consumed, tile_capacity, tile_start, tile_length;
  bool positions;
} select_sink;

static b2nd_exec_status_t select_read(void *ctx, const size_t *indices, size_t count,
                                      void *dst, size_t bytes, b2nd_exec_error_t *error) {
  (void)error;
  select_sink *s = ctx;
  b2nd_exec_status_t status = s->values->read(s->values->context, indices, count, dst, bytes, error);
  if (status) return status;
  s->tile_length = 0;
  if (s->tile && count && count <= s->tile_capacity) {
    for (size_t j = 1; j < count; j++) if (indices[j] != indices[0] + j) return B2ND_EXEC_SUCCESS;
    memcpy(s->tile, dst, count * s->width);
    s->tile_start = indices[0];
    s->tile_length = count;
  }
  return B2ND_EXEC_SUCCESS;
}

static int select_flush(select_sink *s) {
  if (!s->used) return 0;
  int64_t start = s->output->shape[0];
  if (s->used > (uint64_t)(INT64_MAX - start)) return BLOSC2_ERROR_INVALID_PARAM;
  int64_t end = start + (int64_t)s->used;
  int rc = b2nd_resize(s->output, &end, NULL);
  int64_t n = (int64_t)s->used;
  if (rc >= 0 && s->output->extchunknitems == (int64_t)s->capacity) {
    /* A complete physical chunk needs no read/modify/write of its initial zeros. */
    memset(s->buffer + s->used*s->width, 0, (s->capacity-s->used)*s->width);
    int64_t updated;
    int32_t bytes = (int32_t)(s->capacity*s->width);
    if (s->encoder) {
      int32_t cbytes = blosc2_compress_ctx(s->encoder, s->buffer, bytes, s->encoded,
                                          bytes + BLOSC2_MAX_OVERHEAD);
      updated = cbytes > 0 ? blosc2_schunk_update_chunk(s->output->sc, start / (int64_t)s->capacity,
                                                       s->encoded, true) : BLOSC2_ERROR_FAILURE;
    } else updated = blosc2_schunk_update_buffer(s->output->sc, start / (int64_t)s->capacity,
                                                 s->buffer, bytes);
    rc = updated < 0 ? (int)updated : 0;
    s->output->chunk_cache.nchunk = -1;
  } else if (rc >= 0) {
    rc = b2nd_set_slice_cbuffer(s->buffer, &n, n*(int64_t)s->width, &start, &end, s->output);
  }
  s->used = 0;
  return rc;
}

static b2nd_exec_status_t select_write(void *ctx, size_t offset, size_t count, const void *src,
                                       size_t bytes, b2nd_exec_error_t *error) {
  (void)error;
  select_sink *s = ctx;
  if (offset != s->consumed || bytes < count) return B2ND_EXEC_ERR_INVALID_ARG;
  s->consumed += count;
  const uint8_t *mask = src;
  if (s->tile_length == count && s->tile_start == offset) {
    for (size_t i = 0; i < count; i++) {
      if (!mask[i]) continue;
      if (s->nmatched < s->matched_capacity) s->matched[s->nmatched++] = (int64_t)(offset + i);
      uint8_t *dst = s->buffer + s->used * s->width;
      const uint8_t *src_item = s->tile + i * s->width;
      switch (s->width) {
        case 1: *dst = *src_item; break;
        case 2: memcpy(dst, src_item, 2); break;
        case 4: memcpy(dst, src_item, 4); break;
        case 8: memcpy(dst, src_item, 8); break;
        default: memcpy(dst, src_item, s->width); break;
      }
      if (++s->used == s->capacity && select_flush(s) < 0) return B2ND_EXEC_ERR_EVAL;
    }
    return B2ND_EXEC_SUCCESS;
  }
  for (size_t t = 0; t < count;) {
    size_t indices[256], n = 0, room = s->capacity - s->used;
    while (t < count && n < 256 && n < room) {
      if (mask[t]) indices[n++] = s->segments ? original_index(s->segments, offset + t) : offset + t;
      t++;
    }
    for (size_t i = 0; i < n && s->nmatched < s->matched_capacity; ++i)
      s->matched[s->nmatched++] = (int64_t)indices[i];
    uint8_t *dest = s->buffer + s->used * s->width;
    if (s->positions) {
      for (size_t i = 0; i < n; i++) {
        int64_t pos = (int64_t)indices[i];
        memcpy(dest + i*sizeof(pos), &pos, sizeof(pos));
      }
    } else if (n) {
      b2nd_exec_status_t status = s->values->read(s->values->context, indices, n, dest, n*s->width, error);
      if (status) return status;
    }
    s->used += n;
    if (s->used == s->capacity && select_flush(s) < 0) return B2ND_EXEC_ERR_EVAL;
  }
  return B2ND_EXEC_SUCCESS;
}

b2nd_exec_status_t b2nd_eval_extended(const b2nd_exec_node_t *nodes, size_t count,
                                      const b2nd_source_t *sources, size_t ninputs,
                                      b2nd_exec_dtype_t result, const void *initial,
                                      void *dst, size_t bytes, unsigned *flags) {
  return b2nd_extended_run(nodes, count, sources, ninputs, result, initial, dst, bytes, flags, NULL);
}

b2nd_exec_status_t b2nd_select_extended(const b2nd_exec_node_t *nodes, size_t count,
                                        const b2nd_source_t *sources, size_t ninputs,
                                        const b2nd_source_t *values, b2nd_array_t *out, unsigned *flags) {
  if (!out || !out->sc || out->ndim != 1 || out->shape[0] || out->chunkshape[0] <= 0 ||
      out->sc->typesize <= 0 || (values && !values->read)) return B2ND_EXEC_ERR_INVALID_ARG;
  size_t w = (size_t)out->sc->typesize, cap = (size_t)out->chunkshape[0];
  if (w != (values ? values->itemsize : sizeof(int64_t)) || cap > INT32_MAX/w)
    return B2ND_EXEC_ERR_INVALID_ARG;
  select_sink sink = {.values=values, .output=out, .width=w, .capacity=cap, .positions=!values};
  sink.buffer = malloc(cap*w);
  if (!sink.buffer) return B2ND_EXEC_ERR_OOM;
  b2nd_exec_status_t rc = b2nd_extended_run(nodes, count, sources, ninputs, B2ND_DTYPE_BOOL, NULL,
                                             &sink, 0, flags, select_write);
  if (!rc && select_flush(&sink) < 0) rc = B2ND_EXEC_ERR_EVAL;
  free(sink.buffer);
  return rc;
}

b2nd_exec_status_t b2nd_select(const b2nd_schedule_t *predicate, b2nd_array_t *source,
                               size_t offset, b2nd_exec_dtype_t dtype, b2nd_array_t *values,
                               bool positions, b2nd_array_t *out, int64_t *matched, size_t matched_capacity, size_t budget,
                               b2nd_exec_report_t *report, b2nd_exec_error_t *error) {
  return b2nd_select_fields(predicate, &source, &offset, &dtype, 1, values, positions, out, matched,
                            matched_capacity, budget, report, error);
}

b2nd_exec_status_t b2nd_select_fields(const b2nd_schedule_t *predicate, b2nd_array_t *const *sources,
                                      const size_t *offsets, const b2nd_exec_dtype_t *types, size_t ninputs,
                                      b2nd_array_t *values, bool positions, b2nd_array_t *out, int64_t *matched,
                                      size_t matched_capacity, size_t budget, b2nd_exec_report_t *report,
                                      b2nd_exec_error_t *error) {
  if (!sources || !offsets || !types || !ninputs || ninputs > B2ND_EXEC_MAX_INPUTS || !values ||
      !values->sc || !out || out->sc == values->sc) return B2ND_EXEC_ERR_INVALID_ARG;
  b2nd_view_t views[B2ND_EXEC_MAX_INPUTS + 1] = {0};
  b2nd_array_t *arrays[B2ND_EXEC_MAX_INPUTS + 1];
  for (size_t i = 0; i <= ninputs; i++) {
    b2nd_array_t *a = arrays[i] = i == ninputs ? values : sources[i];
    if (!a || !a->sc || a->ndim < 0 || a->ndim > B2ND_EXEC_MAX_RANK || a->sc->typesize <= 0)
      return B2ND_EXEC_ERR_INVALID_ARG;
    int64_t stride = a->sc->typesize;
    views[i].ndim = a->ndim;
    views[i].dtype = i == ninputs ? B2ND_DTYPE_BYTES : types[i];
    views[i].itemsize = i == ninputs ? (size_t)stride : b2nd_numeric_width(types[i]);
    views[i].offset = i == ninputs ? 0 : offsets[i];
    for (int d = a->ndim; d-- > 0;) {
      views[i].shape[d] = a->shape[d];
      views[i].strides[d] = stride;
      if (a->shape[d] < 0 || (a->shape[d] && stride > INT64_MAX / a->shape[d]))
        return B2ND_EXEC_ERR_INVALID_ARG;
      stride *= a->shape[d];
    }
  }
  return b2nd_select_views(predicate, arrays, views, NULL, ninputs, NULL, positions, out, matched, matched_capacity,
                            budget, report, error);
}

b2nd_exec_status_t b2nd_select_views(const b2nd_schedule_t *predicate, b2nd_array_t *const *arrays,
                                      const b2nd_view_t *views, const b2nd_source_t *readers,
                                      size_t ninputs, const b2nd_segments_t *segments, bool positions,
                                      b2nd_array_t *out, int64_t *matched, size_t matched_capacity,
                                      size_t budget, b2nd_exec_report_t *report, b2nd_exec_error_t *error) {
  b2nd_schedule_info_t info = B2ND_SCHEDULE_INFO_INITIALIZER;
  if (!out || !out->sc || out->ndim != 1 || out->shape[0] || out->chunkshape[0] <= 0 ||
      !predicate || !views || !ninputs || ninputs > B2ND_EXEC_MAX_INPUTS || (matched_capacity && !matched) ||
      b2nd_schedule_describe(predicate, &info) || !info.output_ndim || info.output_items > (size_t)INT64_MAX ||
      (positions && out->sc->typesize != (int)sizeof(int64_t))) return B2ND_EXEC_ERR_INVALID_ARG;
  if (segments && (info.output_ndim != 1 || !valid_segments(segments, info.output_items)))
    return B2ND_EXEC_ERR_INVALID_ARG;
  if (!positions && (views[ninputs].dtype != B2ND_DTYPE_BYTES || views[ninputs].ndim != info.output_ndim ||
      views[ninputs].itemsize != (size_t)out->sc->typesize ||
      (segments ? views[ninputs].shape[0] != (int64_t)segments->items :
       memcmp(views[ninputs].shape, info.output_shape, info.output_ndim * sizeof(int64_t)))))
    return B2ND_EXEC_ERR_INVALID_ARG;
  size_t width = out->sc->typesize, cap = out->chunkshape[0];
  if (!width || cap > budget / width) return B2ND_EXEC_ERR_INVALID_ARG;
  budget -= cap*width;
  blosc2_cparams cp;
  size_t encoded_bytes = 0;
  if (cap*width <= 1024*1024 && out->extchunknitems == (int64_t)cap &&
      blosc2_ctx_get_cparams(out->sc->cctx, &cp) == 0 && !cp.prefilter && !cp.use_dict &&
      !cp.compcode2 && cp.compcode < BLOSC_LAST_CODEC && cp.tuner_id == BLOSC_STUNE && !cp.instr_codec &&
      cap*width + BLOSC2_MAX_OVERHEAD <= budget) {
    /* A small compaction chunk does not amortize parallel compression jobs. */
    encoded_bytes = cap*width + BLOSC2_MAX_OVERHEAD;
    budget -= encoded_bytes;
    cp.nthreads = 1;
    cp.blocksize = (int32_t)(out->blocknitems * width);
  }
  select_sink sink = {.segments=segments, .matched=matched, .matched_capacity=matched_capacity, .positions=positions,
                      .output=out, .width=width, .capacity=cap};
  b2nd_operand_t inputs[B2ND_EXEC_MAX_INPUTS];
  b2nd_source_t bound[B2ND_EXEC_MAX_INPUTS + 1];
  size_t borrow = ninputs;
  if (!positions) {
    const b2nd_view_t *v = &views[ninputs];
    for (size_t i = 0; i < ninputs; ++i) {
      if (readers && readers[i].read) continue;
      if ((!arrays || arrays[i] == arrays[ninputs]) && views[i].base == v->base &&
          views[i].offset == v->offset && !views[i].byte_order && views[i].itemsize == width &&
          b2nd_numeric_width(views[i].dtype) == width && views[i].ndim == v->ndim &&
          !memcmp(views[i].shape, v->shape, v->ndim * sizeof(int64_t)) &&
          !memcmp(views[i].strides, v->strides, v->ndim * sizeof(int64_t))) {
        borrow = i;
        break;
      }
    }
  }
  size_t total = ninputs + (!positions && borrow == ninputs);
  size_t remaining = budget;
  for (size_t i = 0; arrays && i < total; ++i) {
    if (readers && i < ninputs && readers[i].read) continue;
    b2nd_array_t *a = arrays[i];
    if (!a) continue;
    if (!a->sc || a->sc == out->sc) return B2ND_EXEC_ERR_INVALID_ARG;
    size_t needed = view_cache_bytes(a, segments != NULL);
    if (needed > remaining) return B2ND_EXEC_ERR_INVALID_ARG;
    remaining -= needed;
  }
  size_t tile_bytes = !segments && borrow < ninputs && info.tile_items <= remaining/width ? info.tile_items*width : 0;
  b2nd_exec_status_t status = bind_views(views, arrays, total, budget - tile_bytes, bound,
                                          readers, readers ? ninputs : 0, segments != NULL);
  if (status) return status;
  if (!positions) sink.values = &bound[borrow];
  segment_reader mappings[B2ND_EXEC_MAX_INPUTS];
  for (size_t i = 0; i < ninputs; i++) {
    inputs[i] = (b2nd_operand_t)B2ND_OPERAND_INITIALIZER;
    inputs[i].kind = B2ND_OPERAND_SOURCE;
    const b2nd_source_t *source = readers && readers[i].read ? &readers[i] : &bound[i];
    inputs[i].as.source = *source;
    if (segments && source->ndim && (source->ndim != 1 || source->shape[0] != 1)) {
      if (source->ndim != 1 || source->shape[0] != (int64_t)segments->items) {
        status = B2ND_EXEC_ERR_INVALID_ARG;
        goto done;
      }
      mappings[i] = (segment_reader){source, segments};
      inputs[i].as.source.context = &mappings[i];
      inputs[i].as.source.read = read_segments;
      inputs[i].as.source.shape[0] = (int64_t)info.output_items;
    }
    if (i == borrow && tile_bytes) {
      sink.tile = malloc(tile_bytes);
      if (!sink.tile) { status = B2ND_EXEC_ERR_OOM; goto done; }
      sink.tile_capacity = info.tile_items;
      inputs[i].as.source.context = &sink;
      inputs[i].as.source.read = select_read;
    }
  }
  sink.buffer = malloc(cap*width);
  if (!sink.buffer) { status = B2ND_EXEC_ERR_OOM; goto done; }
  if (encoded_bytes) {
    sink.encoded = malloc(encoded_bytes);
    sink.encoder = blosc2_create_cctx(cp);
    if (!sink.encoded || !sink.encoder) { status = B2ND_EXEC_ERR_OOM; goto done; }
  }
  b2nd_output_t output = B2ND_OUTPUT_INITIALIZER;
  output.kind = B2ND_OUTPUT_SINK;
  output.as.sink = (b2nd_sink_t){.dtype=B2ND_DTYPE_BOOL, .itemsize=1, .ndim=info.output_ndim,
                                 .context=&sink, .write=select_write};
  memcpy(output.as.sink.shape, info.output_shape, info.output_ndim * sizeof(int64_t));
  status = b2nd_execute(predicate, inputs, ninputs, &output, NULL, report, error);
  if (!status && (sink.consumed != info.output_items || select_flush(&sink) < 0))
    status = B2ND_EXEC_ERR_EVAL;
  if (report && report->struct_size >= B2ND_EXEC_REPORT_V1_SIZE) {
    report->output_buffer_bytes += cap*width + encoded_bytes;
    report->staging_bytes += sink.tile ? tile_bytes : 0;
    for (size_t i = 0; i < total; ++i)
      report_reader(readers && i < ninputs && readers[i].read ? &readers[i] : &bound[i], report);
  }
done:
  free(sink.tile);
  free(sink.buffer);
  free(sink.encoded);
  if (sink.encoder) blosc2_free_ctx(sink.encoder);
  b2nd_release_views(bound, total, NULL);
  return status;
}

/* Runs contain normalized numeric keys followed by the logical position. Runs
 * alternate between two streams, so every merge pass uses only sequential I/O. */
static bool sort_row_first(const uint64_t *a, const uint64_t *b, size_t nkeys) {
  for (size_t k = 0; k < nkeys; k++) {
    if (a[k] != b[k]) return a[k] < b[k];
  }
  return true;  /* Equal keys keep the earlier run, even for an unordered subset. */
}

bool b2nd_argsort_extended_available(void) {
#if ME_ARGSORT_REFINE_API >= 3
  return true;
#else
  return false;
#endif
}

/* A spilled row writes batches of final positions directly to its output slice. */
static int write_sorted_positions(b2nd_array_t *out, const int64_t *origin, size_t base, size_t count,
                                  const int64_t *positions) {
  int last = out->ndim - 1;
  int64_t shape[B2ND_MAX_DIM], start[B2ND_MAX_DIM], stop[B2ND_MAX_DIM];
  for (int d = 0; d < last; ++d) {
    shape[d] = 1;
    start[d] = origin[d];
    stop[d] = start[d] + 1;
  }
  shape[last] = (int64_t)count;
  start[last] = (int64_t)base;
  stop[last] = (int64_t)(base + count);
  return b2nd_set_slice_cbuffer((void *)positions, shape, (int64_t)(count * 8), start, stop, out);
}

static int sort_spilled(b2nd_array_t *array, const size_t *offsets, const b2nd_exec_dtype_t *types,
                        size_t nkeys, int64_t *positions, size_t count, size_t width, size_t budget,
                        const int64_t *subset, size_t base, b2nd_array_t *out, const int64_t *origin) {
  if (nkeys > (SIZE_MAX - 64) / 48) return BLOSC2_ERROR_INVALID_PARAM;
  size_t words = nkeys;
  for (size_t k = 0; k < nkeys; ++k) words += extended_order(types[k]);
  size_t rowbytes = (words + 1) * sizeof(uint64_t);
  size_t per_item = rowbytes + width + 3 * sizeof(uint64_t);
  if (budget < 2 * rowbytes || (budget - 2 * rowbytes) / per_item == 0)
    return BLOSC2_ERROR_INVALID_PARAM;
  size_t run = (budget - 2 * rowbytes) / per_item;
  if (!count) return 0;
  if (count == 1) {
    int64_t first = 0;
    if (out) return write_sorted_positions(out, origin, 0, 1, &first);
    positions[0] = subset ? subset[0] : 0;
    return 0;
  }
  if (run >= count) run = count - 1;
  size_t batch = run;
  int rc = BLOSC2_ERROR_MEMORY_ALLOC;
  FILE *files[4] = {NULL};
  uint64_t *rows = malloc(run * rowbytes), *heads = malloc(2 * rowbytes);
  uint8_t *values = malloc(run * width);
  int64_t *order = malloc(run * sizeof(*order)), *scratch = malloc(run * sizeof(*scratch));
  uint64_t *keys = malloc(run * sizeof(*keys));
  if (!rows || !heads || !values || !order || !scratch || !keys) goto done;
  rc = BLOSC2_ERROR_FILE_OPEN;
  for (int f = 0; f < 4; f++) if (!(files[f] = tmpfile())) goto done;
  unsigned bank = 0, stream = 0;
  for (size_t start = 0; start < count; stream ^= 1) {
    size_t n = count - start < run ? count - start : run;
    for (size_t i = 0; i < n; i++) order[i] = (int64_t)i;
    size_t pos = words;
    for (size_t k = nkeys; k-- > 0;) {
      b2nd_field_reader_t *reader = NULL;
      size_t w = sort_width(types[k]);
      rc = b2nd_field_reader_open(array, offsets[k], w, array->sc->chunksize, &reader);
      if (rc < 0) goto done;
      for (size_t j = 0; j < n;) {
        size_t indices[256], lanes = n - j < 256 ? n - j : 256;
        for (size_t i = 0; i < lanes; i++) indices[i] = subset ? (size_t)subset[start+j+i] : base+start+j+i;
        rc = b2nd_field_reader_read(reader, indices, lanes, values + j*w, lanes*w);
        if (rc < 0) break;
        j += lanes;
      }
      b2nd_field_reader_free(reader);
      if (rc < 0) goto done;
      if (!refine_key(types[k], values, n, order, scratch, keys)) {
        rc = BLOSC2_ERROR_INVALID_PARAM; goto done;
      }
      if (extended_order(types[k])) {
        --pos;
        for (size_t i = 0; i < n; ++i) rows[i*(words+1)+pos] = extended_key(types[k], values + i*w, true);
      }
      --pos;
      for (size_t i = 0; i < n; ++i) rows[i*(words+1)+pos] = keys[i];
    }
    for (size_t i = 0; i < n; i++) {
      size_t index = (size_t)order[i];
      uint64_t *row = rows + index*(words+1);
      row[words] = subset ? (uint64_t)subset[start + index] : start + index;
      if (fwrite(row, rowbytes, 1, files[stream]) != 1) { rc = BLOSC2_ERROR_FILE_WRITE; goto done; }
    }
    start += n;
  }
  for (; run < count; run = run > count / 2 ? count : 2 * run) {
    bool final_merge = run >= count - run;
    size_t output = 0;
    for (int f = 0; f < 4; f++) {
      if (fseek(files[f], 0, SEEK_SET)) { rc = BLOSC2_ERROR_FILE_READ; goto done; }
    }
    stream = 0;
    for (size_t start = 0; start < count; stream ^= 1) {
      size_t nleft = count - start < run ? count - start : run;
      size_t nright = count - start - nleft < run ? count - start - nleft : run;
      size_t left[] = {nleft, nright};
      bool ready[] = {false, false};
      while (left[0] || left[1]) {
        for (unsigned f = 0; f < 2; f++) {
          if (left[f] && !ready[f]) {
            if (fread(heads + f*(words+1), rowbytes, 1, files[bank+f]) != 1) {
              rc = BLOSC2_ERROR_FILE_READ; goto done;
            }
            ready[f] = true;
          }
        }
        unsigned f = !ready[0] || (ready[1] && !sort_row_first(heads, heads+words+1, words));
        uint64_t *row = heads + f*(words+1);
        if (final_merge) {
          if (out) {
            size_t used = output % batch;
            order[used++] = (int64_t)row[words];
            if (++output == count || used == batch) {
              rc = write_sorted_positions(out, origin, output - used, used, order);
              if (rc < 0) goto done;
            }
          } else positions[output++] = (int64_t)row[words];
        } else if (fwrite(row, rowbytes, 1, files[(bank^2)+stream]) != 1) {
          rc = BLOSC2_ERROR_FILE_WRITE; goto done;
        }
        left[f]--;
        ready[f] = false;
      }
      start += nleft + nright;
    }
    bank ^= 2;
  }
  rc = 0;
done:
  for (int f = 0; f < 4; f++) if (files[f]) fclose(files[f]);
  free(keys); free(scratch); free(order); free(values); free(heads); free(rows);
  return rc;
}

int b2nd_argsort_subset(b2nd_array_t *array, const size_t *offsets, const b2nd_exec_dtype_t *types,
                 size_t nkeys, const int64_t *subset, size_t count, int64_t *positions, size_t capacity, size_t scratch_budget) {
  if (!array || !array->sc || !nkeys || !offsets || !types || array->ndim != 1 ||
      array->nitems < 0 || (uint64_t)array->nitems > SIZE_MAX / sizeof(int64_t) ||
      (count && !positions) || (!subset && count != (size_t)array->nitems) || count > SIZE_MAX / sizeof(int64_t)) return BLOSC2_ERROR_INVALID_PARAM;
  size_t max_width = 0;
  if (subset) for (size_t i = 0; i < count; i++) {
    if (subset[i] < 0 || subset[i] >= array->nitems) return BLOSC2_ERROR_INVALID_INDEX;
  }
  if (capacity < count * sizeof(*positions)) return BLOSC2_ERROR_INVALID_PARAM;
  for (size_t k = 0; k < nkeys; k++) {
    size_t width = sort_width(types[k]);
    if (!width ||
        offsets[k] > (size_t)array->sc->typesize || width > (size_t)array->sc->typesize - offsets[k])
      return BLOSC2_ERROR_INVALID_PARAM;
    if (width > max_width) max_width = width;
  }
  if (!count) return 0;
  size_t cache_bytes = (size_t)array->sc->chunksize;
  if (cache_bytes > scratch_budget) return BLOSC2_ERROR_INVALID_PARAM;
  if (count > (scratch_budget - cache_bytes) / ((subset == positions ? 24 : 16) + max_width)) {
    return sort_spilled(array, offsets, types, nkeys, positions, count, max_width, scratch_budget - cache_bytes,
                        subset, 0, NULL, NULL);
  }
  if (subset == positions) {
    size_t bytes = count * sizeof(*positions);
    int64_t *copy = malloc(bytes);
    if (!copy) return BLOSC2_ERROR_MEMORY_ALLOC;
    memcpy(copy, subset, bytes);
    int rc = b2nd_argsort_subset(array, offsets, types, nkeys, copy, count, positions, capacity,
                                  scratch_budget - bytes);
    free(copy);
    return rc;
  }
  size_t span = max_width;
#if ME_ARGSORT_REFINE_API >= 2
  size_t available = (scratch_budget - cache_bytes) / count - 16;
  size_t contiguous = 0;
  for (size_t k = 0; k < nkeys; k++) {
    size_t width = sort_width(types[k]);
    if ((types[k] == B2ND_DTYPE_UINT8 || types[k] == B2ND_DTYPE_UINT32) &&
        k && types[k] == types[k-1] && offsets[k] == offsets[k-1] + width &&
        contiguous <= available - width) contiguous += width;
    else contiguous = width;
    if (contiguous > span) span = contiguous;
  }
#endif
  int64_t *scratch = malloc(count * sizeof(*scratch));
  uint64_t *keys = malloc(count * sizeof(*keys));
  uint8_t *values = malloc(count * span);
  int rc = BLOSC2_ERROR_MEMORY_ALLOC;
  if (!scratch || !keys || !values) goto done;
  for (size_t i = 0; i < count; i++) positions[i] = (int64_t)i;
  for (size_t k = nkeys; k-- > 0;) {
    size_t width = sort_width(types[k]);
#if ME_ARGSORT_REFINE_API >= 2
    size_t unit = width;
    if (types[k] == B2ND_DTYPE_UINT8 || types[k] == B2ND_DTYPE_UINT32) {
      while (k && types[k-1] == types[k] && offsets[k] == offsets[k-1] + unit && width <= span - unit) {
        width += unit;
        k--;
      }
    }
#endif
    b2nd_field_reader_t *reader = NULL;
    rc = b2nd_field_reader_open(array, offsets[k], width, cache_bytes, &reader);
    if (rc < 0) goto done;
    for (size_t start = 0; start < count;) {
      size_t indices[1024], lanes = count - start;
      if (lanes > 1024) lanes = 1024;
      for (size_t i = 0; i < lanes; i++) indices[i] = subset ? (size_t)subset[start+i] : start+i;
      rc = b2nd_field_reader_read(reader, indices, lanes, values + start * width, lanes * width);
      if (rc < 0) break;
      start += lanes;
    }
    b2nd_field_reader_free(reader);
    if (rc < 0) goto done;
#if ME_ARGSORT_REFINE_API >= 2
    if (width > unit) {
      if (!me_argsort_refine_text(values, count, width, unit, positions, scratch)) {
        rc = BLOSC2_ERROR_INVALID_PARAM;
        goto done;
      }
      continue;
    }
#endif
    if (!refine_key(types[k], values, count, positions, scratch, keys)) {
      rc = BLOSC2_ERROR_INVALID_PARAM;
      goto done;
    }
  }
  if (subset) for (size_t i = 0; i < count; i++) positions[i] = subset[positions[i]];
  rc = 0;
done:
  free(values);
  free(keys);
  free(scratch);
  return rc;
}

int b2nd_argsort(b2nd_array_t *array, const size_t *offsets, const b2nd_exec_dtype_t *types,
                 size_t nkeys, int64_t *positions, size_t capacity, size_t budget) {
  if (!array || array->nitems < 0) return BLOSC2_ERROR_INVALID_PARAM;
  return b2nd_argsort_subset(array, offsets, types, nkeys, NULL, (size_t)array->nitems,
                             positions, capacity, budget);
}

int b2nd_argsort_rows(b2nd_array_t *array, b2nd_exec_dtype_t dtype, b2nd_array_t *out, size_t budget) {
  if (!array || !array->sc || dtype < B2ND_DTYPE_BOOL || dtype > B2ND_DTYPE_FLOAT64 ||
      (size_t)array->sc->typesize != sort_width(dtype)) return BLOSC2_ERROR_INVALID_PARAM;
  size_t offset = 0;
  return b2nd_argsort_rows_by(array, &offset, &dtype, 1, out, budget);
}

typedef struct {
  const size_t *offsets;
  const b2nd_exec_dtype_t *types;
  size_t nkeys, width, cols, start, stop;
  const uint8_t *values;
  int64_t *positions, *scratch;
  uint8_t *field;
  int rc;
  bool reversed;
} row_sort_job;

static void sort_rows(void *arg) {
  row_sort_job *j = arg;
  uint64_t *keys = (uint64_t *)(j->scratch + j->cols);
  for (size_t r = j->start; r < j->stop; ++r) {
    int64_t *order = j->positions + r * j->cols;
    for (size_t c = 0; c < j->cols; ++c) order[c] = (int64_t)c;
    for (size_t k = j->nkeys; k-- > 0;) {
      const uint8_t *key = j->values + r * j->cols * j->width + j->offsets[k];
      if (j->field) {
        size_t w = sort_width(j->types[k]);
        if (j->reversed) {
          for (size_t c = 0; c < j->cols; ++c) memcpy(j->field + c*w, key - c*j->width, w);
        } else {
          b2nd_copy_strided(j->field, w, key, j->width, j->cols, w);
        }
        key = j->field;
      }
      if (!refine_key(j->types[k], key, j->cols, order, j->scratch, keys)) {
        j->rc = BLOSC2_ERROR_INVALID_PARAM;
        return;
      }
    }
  }
}

int b2nd_argsort_rows_by(b2nd_array_t *array, const size_t *offsets, const b2nd_exec_dtype_t *types,
                         size_t nkeys, b2nd_array_t *out, size_t budget) {
  if (!array || !out || !array->sc || !out->sc || array->sc == out->sc ||
      array->ndim < 1 || array->ndim > B2ND_MAX_DIM || array->ndim != out->ndim ||
      array->nitems < 0 || array->nitems != out->nitems || (uint64_t)array->nitems > SIZE_MAX ||
      out->sc->typesize != sizeof(int64_t) || out->dtype_format != DTYPE_NUMPY_FORMAT || !out->dtype ||
      !offsets || !types || !nkeys || array->sc->typesize <= 0 ||
      (uint64_t)array->nitems > INT64_MAX/8) return BLOSC2_ERROR_INVALID_PARAM;
  size_t width = (size_t)array->sc->typesize, widest = 0;
  for (size_t k = 0; k < nkeys; k++) {
    size_t w = sort_width(types[k]);
    if (!w || offsets[k] > width || w > width - offsets[k]) return BLOSC2_ERROR_INVALID_PARAM;
    if (w > widest) widest = w;
  }
  const uint16_t one = 1;
  char endian = *(const uint8_t *)&one ? '<' : '>';
  const char *output_type = out->dtype;
  if (*output_type == '=' || *output_type == endian) ++output_type;
  if (strcmp(output_type, "i8") != 0) return BLOSC2_ERROR_INVALID_PARAM;
  const char *path = array->sc->storage->urlpath, *out_path = out->sc->storage->urlpath;
  if (path && out_path && strcmp(path, out_path) == 0) return BLOSC2_ERROR_INVALID_PARAM;
  int row_axis = array->ndim-2, col_axis = array->ndim-1;
  int64_t start[B2ND_MAX_DIM] = {0}, stop[B2ND_MAX_DIM], shape[B2ND_MAX_DIM];
  for (int d = 0; d < array->ndim; ++d) {
    if (array->shape[d] != out->shape[d]) return BLOSC2_ERROR_INVALID_PARAM;
    shape[d] = stop[d] = 1;
  }
  if (!array->nitems) return 0;
  size_t cols = (size_t)array->shape[col_axis], rows = row_axis < 0 ? 1 : (size_t)array->shape[row_axis];
  size_t cache = (size_t)array->sc->chunksize;
  if (cache > budget || !cols || !rows || (row_axis >= 0 && out->chunkshape[row_axis] <= 0))
    return BLOSC2_ERROR_INVALID_PARAM;
  bool direct = nkeys == 1 && widest == width;
  size_t per_row_item = 16 + (direct ? 0 : widest);
  if (cols > (budget - cache) / (per_row_item + 8 + width)) {
    for (size_t base = 0; base < (size_t)array->nitems; base += cols) {
      size_t index = base / cols;
      for (int d = row_axis; d >= 0; --d) {
        start[d] = (int64_t)(index % (size_t)array->shape[d]);
        index /= (size_t)array->shape[d];
      }
      int rc = sort_spilled(array, offsets, types, nkeys, NULL, cols, widest, budget - cache,
                            NULL, base, out, start);
      if (rc < 0) return rc;
    }
    return 0;
  }
  size_t slab = (budget - cache - cols * per_row_item) / (cols * (8 + width));
  size_t chunk_rows = row_axis < 0 ? 1 : (size_t)out->chunkshape[row_axis];
  if (slab > chunk_rows) slab = chunk_rows;
  if (slab > rows) slab = rows;
  /* Share the decoded slab and give each worker private radix scratch.
   * Keep small batches serial, and never shrink the slab to add workers. */
  row_sort_job jobs[8];
  size_t workers = 1;
  size_t room = (budget - cache - slab * cols * (8 + width)) / (cols * per_row_item);
  int limit = array->sc->dctx->nthreads;
  while (workers < sizeof(jobs)/sizeof(jobs[0]) && (int)workers < limit &&
         workers < slab && workers < room && (workers + 1) * 8192 <= slab * cols) ++workers;
  int64_t *positions = malloc(slab * cols * sizeof(*positions));
  int64_t *scratch = malloc(workers * cols * 2 * sizeof(*scratch));
  uint8_t *values = malloc(slab * cols * width);
  int rc = BLOSC2_ERROR_MEMORY_ALLOC;
  uint8_t *field = direct ? NULL : malloc(workers * cols * widest);
  b2nd_field_reader_t *reader = NULL;
  if (!positions || !scratch || !values || (!direct && !field)) goto done;
  /* A row revisits a stripe of small chunks. Decode each just once with
   * the private reader when the entire stripe fits the remaining budget. */
  size_t room_for_cache = budget - slab * cols * (8 + width) - cols * per_row_item * workers;
  if (cache && cache <= 64 * 1024 && array->ndim == 2 && array->chunkshape[1] > 0 &&
      array->sc->dctx->nthreads > 1 && !array->sc->dctx->postfilter) {
    size_t stripe = 1 + (cols - 1) / (size_t)array->chunkshape[1];
    if (stripe <= room_for_cache / cache) {
      rc = b2nd_field_reader_open(array, 0, width, stripe * cache, &reader);
      if (rc < 0) goto done;
    }
  }
  size_t group_size = rows * cols;
  stop[col_axis] = shape[col_axis] = (int64_t)cols;
  for (size_t group = 0; group < (size_t)array->nitems; group += group_size) {
    size_t index = group / group_size;
    for (int d = row_axis - 1; d >= 0; --d) {
      start[d] = (int64_t)(index % (size_t)array->shape[d]);
      index /= (size_t)array->shape[d];
      stop[d] = start[d] + 1;
    }
    for (size_t row = 0, n; row < rows; row += n) {
      size_t remaining = rows - row;
      size_t chunk_remaining = chunk_rows - row % chunk_rows;
      n = remaining < slab ? remaining : slab;
      if (n > chunk_remaining) n = chunk_remaining;
      if (row_axis >= 0) {
        start[row_axis] = (int64_t)row;
        stop[row_axis] = (int64_t)(row + n);
        shape[row_axis] = (int64_t)n;
      }
      rc = reader ? b2nd_field_reader_read_range(reader, row * cols, n * cols, values, n * cols * width)
                  : b2nd_get_slice_cbuffer(array, start, stop, values, shape, (int64_t)(n * cols * width));
      if (rc < 0) goto done;
      size_t count = n < workers ? n : workers;
      for (size_t w = 0; w < count; ++w) {
        jobs[w] = (row_sort_job){offsets, types, nkeys, width, cols, w*n/count, (w+1)*n/count,
                                 values, positions, scratch + w*cols*2, direct ? NULL : field + w*cols*widest, 0, false};
      }
      rc = blosc2_run_parallel((int16_t)count, sort_rows, sizeof(*jobs), jobs);
      if (rc < 0) goto done;
      for (size_t w = 0; w < count; ++w) {
        if (jobs[w].rc < 0) { rc = jobs[w].rc; goto done; }
      }
      rc = b2nd_set_slice_cbuffer(positions, shape, (int64_t)(n * cols * 8), start, stop, out);
      if (rc < 0) goto done;
    }
  }
done:
  b2nd_field_reader_free(reader);
  free(field);
  free(values);
  free(scratch);
  free(positions);
  return rc;
}

static b2nd_exec_status_t api_resolve_itemsize(b2nd_exec_dtype_t dtype, size_t supplied,
                                               size_t *out, b2nd_exec_error_t *error) {
  size_t natural = b2nd_numeric_width(dtype);
  if (natural) {
    if (supplied && supplied != natural) {
      return api_set_error(error, B2ND_EXEC_ERR_SIGNATURE, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Input itemsize does not match dtype");
    }
    *out = natural;
    return B2ND_EXEC_SUCCESS;
  }
  if ((dtype == B2ND_DTYPE_STRING || dtype == B2ND_DTYPE_BYTES) && supplied > 0) {
    *out = supplied;
    return B2ND_EXEC_SUCCESS;
  }
  return api_set_error(error, B2ND_EXEC_ERR_SIGNATURE, 0, 0, UINT32_MAX, SIZE_MAX,
                       "Invalid or incomplete dtype specification");
}

static b2nd_reduction_kind_t exec_op_to_public_reducer(b2nd_exec_op op, me_reduction_kind kind) {
  switch (op) {
    case B2ND_EXEC_ARGMIN: return B2ND_REDUCTION_ARGMIN;
    case B2ND_EXEC_ARGMAX: return B2ND_REDUCTION_ARGMAX;
    case B2ND_EXEC_VAR: return B2ND_REDUCTION_VAR;
    case B2ND_EXEC_STD: return B2ND_REDUCTION_STD;
    case B2ND_EXEC_MEAN: return B2ND_REDUCTION_MEAN;
    case B2ND_EXEC_CUMULATIVE_SUM: return B2ND_REDUCTION_CUMULATIVE_SUM;
    case B2ND_EXEC_CUMULATIVE_PROD: return B2ND_REDUCTION_CUMULATIVE_PROD;
    default: break;
  }
  switch (kind) {
    case ME_REDUCTION_SUM: return B2ND_REDUCTION_SUM;
    case ME_REDUCTION_PROD: return B2ND_REDUCTION_PROD;
    case ME_REDUCTION_MIN: return B2ND_REDUCTION_MIN;
    case ME_REDUCTION_MAX: return B2ND_REDUCTION_MAX;
    case ME_REDUCTION_ANY: return B2ND_REDUCTION_ANY;
    case ME_REDUCTION_ALL: return B2ND_REDUCTION_ALL;
    default: return B2ND_REDUCTION_NONE;
  }
}

static bool public_reducer_to_exec_op(b2nd_reduction_kind_t kind, b2nd_exec_op *out) {
  switch (kind) {
    case B2ND_REDUCTION_NONE: *out = B2ND_EXEC_INPUT; return true;
    case B2ND_REDUCTION_SUM: *out = B2ND_EXEC_SUM; return true;
    case B2ND_REDUCTION_PROD: *out = B2ND_EXEC_PROD; return true;
    case B2ND_REDUCTION_MIN: *out = B2ND_EXEC_MIN; return true;
    case B2ND_REDUCTION_MAX: *out = B2ND_EXEC_MAX; return true;
    case B2ND_REDUCTION_ANY: *out = B2ND_EXEC_ANY; return true;
    case B2ND_REDUCTION_ALL: *out = B2ND_EXEC_ALL; return true;
    case B2ND_REDUCTION_ARGMIN: *out = B2ND_EXEC_ARGMIN; return true;
    case B2ND_REDUCTION_ARGMAX: *out = B2ND_EXEC_ARGMAX; return true;
    case B2ND_REDUCTION_VAR: *out = B2ND_EXEC_VAR; return true;
    case B2ND_REDUCTION_STD: *out = B2ND_EXEC_STD; return true;
    case B2ND_REDUCTION_MEAN: *out = B2ND_EXEC_MEAN; return true;
    case B2ND_REDUCTION_CUMULATIVE_SUM: *out = B2ND_EXEC_CUMULATIVE_SUM; return true;
    case B2ND_REDUCTION_CUMULATIVE_PROD: *out = B2ND_EXEC_CUMULATIVE_PROD; return true;
    default: return false;
  }
}

static bool api_copy_in(const void *src, size_t src_size, size_t min_size,
                        void *dst, size_t dst_size) {
  if (src_size < min_size) {
    return false;
  }
  memcpy(dst, src, src_size < dst_size ? src_size : dst_size);
  memcpy(dst, &dst_size, sizeof(size_t));
  return true;
}

static bool api_copy_out(const void *src, size_t src_size, size_t min_size,
                         void *dst, size_t dst_size) {
  if (!dst || dst_size < min_size) {
    return false;
  }
  size_t copy_len = dst_size < src_size ? dst_size : src_size;
  memcpy(dst, src, copy_len);
  memcpy(dst, &dst_size, sizeof(size_t));
  return true;
}

static b2nd_exec_status_t api_read_exec_options(const b2nd_exec_options_t *in,
                                                b2nd_exec_options_t *out,
                                                b2nd_exec_error_t *error) {
  b2nd_exec_options_t local = B2ND_EXEC_OPTIONS_INITIALIZER;
  if (in) {
    if (!api_copy_in(in, in->struct_size, B2ND_EXEC_OPTIONS_V1_SIZE, &local, sizeof(local))) {
      return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Invalid execution options struct_size");
    }
    if (local.execution < B2ND_EXEC_POLICY_INTERPRET || local.execution > B2ND_EXEC_POLICY_AUTO ||
        local.compiler < B2ND_COMPILER_DEFAULT || local.compiler > B2ND_COMPILER_CC ||
        local.math_backend < B2ND_MATH_DEFAULT || local.math_backend > B2ND_MATH_SCALAR ||
        local.fp_mode < B2ND_FP_MODE_DEFAULT || local.fp_mode > B2ND_FP_MODE_FAST ||
        local.math_accuracy < B2ND_ACCURACY_DEFAULT || local.math_accuracy > B2ND_ACCURACY_U35 ||
        local.casting < B2ND_CAST_UNSAFE || local.casting > B2ND_CAST_SAFE) {
      return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Invalid execution options value");
    }
  }
  *out = local;
  return B2ND_EXEC_SUCCESS;
}

static const me_jit_options *api_jit_options(const b2nd_exec_options_t *opts, me_jit_options *jit) {
  if (!opts->compiler_path && !opts->compiler_flags && !opts->compiler_cache_dir &&
      !opts->compiler_trace && !opts->compiler_output) return NULL;
  *jit = (me_jit_options){.compiler=opts->compiler_path, .cflags=opts->compiler_flags,
                         .cache_dir=opts->compiler_cache_dir, .trace=opts->compiler_trace,
                         .compiler_output=opts->compiler_output};
  return jit;
}

static b2nd_exec_status_t api_read_reduce_opts(const b2nd_reduce_options_t *in,
                                               b2nd_reduce_options_t *out,
                                               b2nd_exec_error_t *error) {
  b2nd_reduce_options_t local = B2ND_REDUCE_OPTIONS_INITIALIZER;
  if (in) {
    if (!api_copy_in(in, in->struct_size, B2ND_REDUCE_OPTIONS_V1_SIZE, &local, sizeof(local))) {
      return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Invalid reduction options struct_size");
    }
  }
  *out = local;
  return B2ND_EXEC_SUCCESS;
}

static b2nd_fp_mode_t api_fp_mode_from_name(const char *name) {
  if (!name) return B2ND_FP_MODE_DEFAULT;
  if (strcmp(name, "strict") == 0) return B2ND_FP_MODE_STRICT;
  if (strcmp(name, "contract") == 0) return B2ND_FP_MODE_CONTRACT;
  if (strcmp(name, "fast") == 0) return B2ND_FP_MODE_FAST;
  return B2ND_FP_MODE_DEFAULT;
}

static b2nd_math_backend_t api_math_backend_from_name(const char *name) {
  if (!name) return B2ND_MATH_DEFAULT;
  if (strcmp(name, "auto") == 0) return B2ND_MATH_AUTO;
  if (strcmp(name, "system") == 0) return B2ND_MATH_SYSTEM;
  if (strcmp(name, "sleef") == 0) return B2ND_MATH_SLEEF;
  if (strcmp(name, "accelerate") == 0) return B2ND_MATH_ACCELERATE;
  if (strcmp(name, "scalar") == 0) return B2ND_MATH_SCALAR;
  return B2ND_MATH_DEFAULT;
}

static b2nd_math_accuracy_t api_math_accuracy_from_name(const char *name) {
  if (!name) return B2ND_ACCURACY_DEFAULT;
  if (strcmp(name, "u10") == 0) return B2ND_ACCURACY_U10;
  if (strcmp(name, "u35") == 0) return B2ND_ACCURACY_U35;
  return B2ND_ACCURACY_DEFAULT;
}

static void api_fill_plan_info(const b2nd_exec_plan_info *native, size_t nstages,
                               b2nd_exec_op root_op, b2nd_plan_info_t *out) {
  *out = (b2nd_plan_info_t)B2ND_PLAN_INFO_INITIALIZER;
  out->dtype = me_to_api_dtype(native->dtype);
  out->itemsize = native->itemsize;
  out->ninputs = native->ninputs;
  out->nstages = nstages;
  out->reduction = native->reduction;
  out->identity = native->identity;
  out->partitionable = native->partitionable;
  out->has_jit = native->has_jit;
  out->cardinality = (b2nd_cardinality_t)native->cardinality;
  out->context_ndim = native->context_ndim;
  out->map_dtype = me_to_api_dtype(native->map_dtype);
  out->map_itemsize = native->map_itemsize;
  out->reducer = exec_op_to_public_reducer(root_op, native->reducer);
  out->plan_metadata_bytes = native->plan_metadata_bytes;
  out->has_axes = native->has_axes;
  out->keepdims = native->keepdims;
  out->has_initial = native->has_initial;
  out->include_initial = native->include_initial;
  out->has_where = native->has_where;
  out->naxes = native->naxes;
  if (native->naxes && native->naxes <= B2ND_EXEC_MAX_RANK) {
    memcpy(out->axes, native->axes, native->naxes * sizeof(int));
  }
  out->where_slot = native->where_slot;
  out->fp_mode = api_fp_mode_from_name(native->fp_mode);
  out->math_backend = api_math_backend_from_name(native->math_backend);
  out->math_accuracy = api_math_accuracy_from_name(native->sleef_accuracy);
}

static void api_fill_sched_info(const b2nd_exec_schedule_info *native, size_t nstages,
                                size_t intermediate_bytes, b2nd_exec_dtype_t out_dtype,
                                size_t out_itemsize, bool is_partition,
                                b2nd_schedule_info_t *out) {
  *out = (b2nd_schedule_info_t)B2ND_SCHEDULE_INFO_INITIALIZER;
  out->nstages = nstages;
  out->nitems = native->nitems;
  out->tile_items = native->tile_items;
  out->mapped_bytes = native->mapped_bytes;
  out->reducer_bytes = native->reducer_bytes;
  out->output_items = native->output_items;
  out->schedule_metadata_bytes = native->schedule_metadata_bytes;
  out->ndim = native->ndim;
  if (native->ndim <= B2ND_EXEC_MAX_RANK) {
    memcpy(out->shape, native->shape, native->ndim * sizeof(int64_t));
  }
  out->broadcast_gather_bytes = native->broadcast_gather_bytes;
  out->output_ndim = native->output_ndim;
  if (native->output_ndim <= B2ND_EXEC_MAX_RANK) {
    memcpy(out->output_shape, native->output_shape, native->output_ndim * sizeof(int64_t));
  }
  out->reduction_groups = native->reduction_groups;
  out->reduction_lanes = native->reduction_lanes;
  out->intermediate_bytes = intermediate_bytes;
  out->output_dtype = out_dtype;
  out->output_itemsize = out_itemsize;
  out->pairwise_sum = native->pairwise_sum;
  out->is_partition_schedule = is_partition;
}

static b2nd_exec_status_t api_wrap_plan(bool is_staged, b2nd_exec_plan *single,
                                        b2nd_exec_staged_plan *staged,
                                        b2nd_plan_t **retained, size_t nretained,
                                        b2nd_plan_t **out, b2nd_exec_error_t *error) {
  b2nd_plan_t *plan = calloc(1, sizeof(*plan));
  if (!plan) {
    if (is_staged) {
      b2nd_exec_staged_plan_free(staged);
    } else {
      b2nd_exec_plan_free(single);
    }
    free(retained);
    return api_set_error(error, B2ND_EXEC_ERR_OOM, 0, 0, UINT32_MAX, SIZE_MAX,
                         "Cannot allocate public execution plan");
  }
  plan->refcount = 1;
  plan->is_staged = is_staged;
  plan->single = single;
  plan->staged = staged;
  plan->retained = retained;
  plan->nretained = nretained;
  for (size_t i = 0; i < nretained; i++) {
    api_plan_retain(retained[i]);
  }
  *out = plan;
  return B2ND_EXEC_SUCCESS;
}

static b2nd_exec_status_t api_convert_reduce_opts(const b2nd_reduce_options_t *pub,
                                                  b2nd_exec_op *root_op_out,
                                                  b2nd_exec_reduce_opts *native_out,
                                                  me_dtype *acc_out,
                                                  b2nd_exec_error_t *error) {
  b2nd_exec_op root_op = B2ND_EXEC_INPUT;
  if (!public_reducer_to_exec_op(pub->reduction, &root_op)) {
    return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                         "Invalid reduction kind");
  }
  if ((!pub->has_axes && pub->naxes) || pub->naxes > B2ND_EXEC_MAX_RANK) {
    return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                         "Invalid reduction axes");
  }
  me_dtype init_dtype = ME_AUTO;
  me_dtype acc = ME_AUTO;
  if (!api_to_me_dtype(pub->initial_dtype, &init_dtype) ||
      !api_to_me_dtype(pub->accumulator, &acc)) {
    return api_set_error(error, B2ND_EXEC_ERR_SIGNATURE, 0, 0, UINT32_MAX, SIZE_MAX,
                         "Invalid reduction dtype");
  }
  if (pub->has_initial) {
    size_t iw = b2nd_numeric_width(pub->initial_dtype);
    if (!iw || iw != pub->initial_size ||
        (pub->initial_category != B2ND_CAPTURE_TYPED &&
         pub->initial_category != B2ND_CAPTURE_WEAK)) {
      return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Malformed reduction initial scalar");
    }
  } else if (pub->initial_size || pub->initial_dtype != B2ND_DTYPE_AUTO) {
    return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                         "Unexpected reduction initial scalar payload");
  }
  *native_out = (b2nd_exec_reduce_opts){0};
  native_out->struct_size = sizeof(*native_out);
  native_out->has_axes = pub->has_axes;
  native_out->naxes = pub->naxes;
  if (pub->naxes) {
    memcpy(native_out->axes, pub->axes, pub->naxes * sizeof(int));
  }
  native_out->keepdims = pub->keepdims;
  native_out->include_initial = pub->include_initial;
  native_out->has_initial = pub->has_initial;
  native_out->initial_dtype = init_dtype;
  native_out->initial_category = pub->initial_category == B2ND_CAPTURE_WEAK
      ? ME_CAPTURE_WEAK : ME_CAPTURE_TYPED;
  memcpy(native_out->initial_scalar, pub->initial_scalar, sizeof(native_out->initial_scalar));
  native_out->initial_size = pub->initial_size;
  *root_op_out = root_op;
  *acc_out = acc;
  return B2ND_EXEC_SUCCESS;
}

static bool api_looks_like_menudet(const char *source) {
  const char *p = source;
  for (;;) {
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') {
      p++;
    }
    if (*p == '#') {
      while (*p && *p != '\n') {
        p++;
      }
      continue;
    }
    break;
  }
  return strncmp(p, "def", 3) == 0 && (p[3] == ' ' || p[3] == '\t');
}

bool b2nd_exec_available(void) {
  return true;
}

unsigned b2nd_exec_mean_api(void) {
#ifdef ME_SATURATING_MEAN_SPAN_API
  return B2ND_EXEC_MEAN_API;
#else
  return 4;
#endif
}

unsigned b2nd_exec_complex_reductions_api(void) {
#if ME_SCAN_SPAN_API >= 9
  return B2ND_EXEC_COMPLEX_REDUCTIONS_API;
#elif ME_SCAN_SPAN_API >= 8
  return 7;
#elif ME_SCAN_SPAN_API >= 6
  return 5;
#elif ME_SCAN_SPAN_API >= 5
  return 4;
#elif ME_SCAN_SPAN_API >= 4
  return 3;
#else
  return 2;
#endif
}


b2nd_exec_status_t b2nd_plan_from_expr(const char *source, const b2nd_exec_input_spec_t *inputs,
                                       size_t ninputs, const b2nd_exec_options_t *exec_opts,
                                       const b2nd_expr_options_t *expr_opts,
                                       b2nd_plan_t **out, b2nd_exec_error_t *error) {
  if (out) {
    *out = NULL;
  }
  api_clear_error(error);
  if (!out || !source || (ninputs && !inputs) || ninputs > B2ND_EXEC_MAX_INPUTS) {
    return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                         "Invalid expression plan arguments");
  }
  b2nd_exec_options_t eopts;
  b2nd_exec_status_t st = api_read_exec_options(exec_opts, &eopts, error);
  if (st != B2ND_EXEC_SUCCESS) {
    return st;
  }
  b2nd_expr_options_t xopts = B2ND_EXPR_OPTIONS_INITIALIZER;
  if (expr_opts) {
    if (!api_copy_in(expr_opts, expr_opts->struct_size, B2ND_EXPR_OPTIONS_V1_SIZE,
                     &xopts, sizeof(xopts))) {
      return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Invalid expression options struct_size");
    }
  }
  b2nd_reduce_options_t ropts = B2ND_REDUCE_OPTIONS_INITIALIZER;
  if (xopts.reduce) {
    st = api_read_reduce_opts(xopts.reduce, &ropts, error);
    if (st != B2ND_EXEC_SUCCESS) {
      return st;
    }
  }
  if (xopts.lang < B2ND_EXEC_LANG_AUTO || xopts.lang > B2ND_EXEC_LANG_MENUDET_0_2 ||
      (xopts.ncaptures && !xopts.captures) || xopts.ncaptures > B2ND_EXEC_MAX_CAPTURES ||
      xopts.cardinality < B2ND_CARDINALITY_INFER || xopts.cardinality > B2ND_CARDINALITY_BLOCK_SCALAR) {
    return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                         "Invalid expression language or capture bounds");
  }
  me_input_spec me_inputs[B2ND_EXEC_MAX_INPUTS] = {{0}};
  for (size_t i = 0; i < ninputs; i++) {
    if (!inputs[i].name || !inputs[i].name[0]) {
      return api_set_error(error, B2ND_EXEC_ERR_SIGNATURE, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Expression input requires a non-empty name");
    }
    me_dtype dt = ME_AUTO;
    if (!api_to_me_dtype(inputs[i].dtype, &dt) || dt == ME_AUTO) {
      return api_set_error(error, B2ND_EXEC_ERR_SIGNATURE, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Expression inputs require concrete dtypes");
    }
    size_t width = 0;
    st = api_resolve_itemsize(inputs[i].dtype, inputs[i].itemsize, &width, error);
    if (st != B2ND_EXEC_SUCCESS) {
      return st;
    }
    me_inputs[i].name = inputs[i].name;
    me_inputs[i].dtype = dt;
    me_inputs[i].itemsize = width;
  }
  me_capture me_captures[B2ND_EXEC_MAX_CAPTURES] = {{{0}, NULL, ME_CAPTURE_TYPED}};
  for (size_t i = 0; i < xopts.ncaptures; i++) {
    const b2nd_exec_capture_t *cap = &xopts.captures[i];
    if (!cap->spec.name || !cap->spec.name[0] || !cap->value) {
      return api_set_error(error, B2ND_EXEC_ERR_SIGNATURE, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Expression capture requires name and value");
    }
    me_dtype dt = ME_AUTO;
    if (!api_to_me_dtype(cap->spec.dtype, &dt) || dt == ME_AUTO) {
      return api_set_error(error, B2ND_EXEC_ERR_SIGNATURE, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Expression capture requires a concrete dtype");
    }
    size_t width = 0;
    st = api_resolve_itemsize(cap->spec.dtype, cap->spec.itemsize, &width, error);
    if (st != B2ND_EXEC_SUCCESS) {
      return st;
    }
    me_captures[i].spec.name = cap->spec.name;
    me_captures[i].spec.dtype = dt;
    me_captures[i].spec.itemsize = width;
    me_captures[i].value = cap->value;
    me_captures[i].category = cap->category == B2ND_CAPTURE_WEAK
        ? ME_CAPTURE_WEAK : ME_CAPTURE_TYPED;
  }
  me_dtype sig_out_dt = ME_AUTO;
  if (!api_to_me_dtype(xopts.output_dtype, &sig_out_dt)) {
    return api_set_error(error, B2ND_EXEC_ERR_SIGNATURE, 0, 0, UINT32_MAX, SIZE_MAX,
                         "Invalid output dtype constraint");
  }
  me_signature sig = ME_SIGNATURE_INITIALIZER;
  sig.inputs = ninputs ? me_inputs : NULL;
  sig.ninputs = ninputs;
  sig.captures = xopts.ncaptures ? me_captures : NULL;
  sig.ncaptures = xopts.ncaptures;
  sig.output_dtype = sig_out_dt;
  sig.output_itemsize = xopts.output_itemsize;
  sig.cardinality = (me_cardinality)xopts.cardinality;
  sig.context_ndim = xopts.context_ndim;
  sig.casting = (me_casting)eopts.casting;
  sig.integer_powers = eopts.integer_powers;

  b2nd_exec_op root_op = B2ND_EXEC_INPUT;
  b2nd_exec_reduce_opts native_ropts = {0};
  me_dtype red_acc = ME_AUTO;
  st = api_convert_reduce_opts(&ropts, &root_op, &native_ropts, &red_acc, error);
  if (st != B2ND_EXEC_SUCCESS) {
    return st;
  }

  bool is_menudet = false;
  const char *version = NULL;
  if (xopts.lang == B2ND_EXEC_LANG_MENUDET_0_1) {
    is_menudet = true;
    version = "0.1";
  } else if (xopts.lang == B2ND_EXEC_LANG_MENUDET_0_2) {
    is_menudet = true;
    version = "0.2";
  } else if (xopts.lang == B2ND_EXEC_LANG_AUTO && api_looks_like_menudet(source)) {
    is_menudet = true;
    version = "0.2";
  }

  me_jit_options jit_options;
  me_prepare_options popts = ME_PREPARE_OPTIONS_INITIALIZER;
  popts.jit_options = api_jit_options(&eopts, &jit_options);
  popts.execution = (me_execution_policy)eopts.execution;
  popts.inherit_environment = eopts.inherit_environment;
  popts.menudet_forbidden_features = is_menudet ? xopts.forbidden_features : 0;
  popts.math_backend = (me_math_backend)eopts.math_backend;
  popts.jit_compiler = (me_jit_compiler)eopts.compiler;
  popts.fp_mode = (me_fp_mode)eopts.fp_mode;
  popts.math_accuracy = (me_math_accuracy)eopts.math_accuracy;
  if (!is_menudet && xopts.forbidden_features) {
    return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                         "Forbidden Menudet feature flags are invalid for formula expressions");
  }

  me_kernel *kernel = NULL;
  me_error me_err = {0};
  me_status mst = is_menudet
      ? me_prepare_menudet(version, source, &sig, &popts, &kernel, &me_err)
      : me_prepare_formula(source, &sig, &popts, &kernel, &me_err);
  if (mst != ME_SUCCESS) {
    return api_from_me_error(error, mst, &me_err, UINT32_MAX, SIZE_MAX);
  }

  b2nd_exec_plan *single = NULL;
  mst = b2nd_exec_prepare_kernel_ex(&kernel, true, root_op,
                                    root_op != B2ND_EXEC_INPUT ? &native_ropts : NULL,
                                    red_acc, ropts.has_where_slot, ropts.ddof,
                                    &single, &me_err);
  if (mst != ME_SUCCESS) {
    me_kernel_free(kernel);
    return api_from_me_error(error, mst, &me_err, UINT32_MAX, SIZE_MAX);
  }
  return api_wrap_plan(false, single, NULL, NULL, 0, out, error);
}

const me_kernel *b2nd_plan_borrow_map_kernel(const b2nd_plan_t *plan) {
  return plan && !plan->is_staged ? b2nd_exec_plan_borrow_map_kernel(plan->single) : NULL;
}

b2nd_exec_status_t b2nd_plan_from_kernel(me_kernel **kernel, bool take_ownership,
                                         const b2nd_reduce_options_t *reduce_opts,
                                         b2nd_plan_t **out, b2nd_exec_error_t *error) {
  if (out) {
    *out = NULL;
  }
  api_clear_error(error);
  if (!out || !kernel || !*kernel) {
    return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                         "Invalid kernel plan arguments");
  }
  b2nd_reduce_options_t ropts = B2ND_REDUCE_OPTIONS_INITIALIZER;
  b2nd_exec_status_t st = api_read_reduce_opts(reduce_opts, &ropts, error);
  if (st != B2ND_EXEC_SUCCESS) {
    return st;
  }
  b2nd_exec_op root_op = B2ND_EXEC_INPUT;
  b2nd_exec_reduce_opts native_ropts = {0};
  me_dtype red_acc = ME_AUTO;
  st = api_convert_reduce_opts(&ropts, &root_op, &native_ropts, &red_acc, error);
  if (st != B2ND_EXEC_SUCCESS) {
    return st;
  }
  b2nd_exec_plan *single = NULL;
  me_error me_err = {0};
  me_status mst = b2nd_exec_prepare_kernel_ex(
      kernel, take_ownership, root_op,
      (root_op != B2ND_EXEC_INPUT || reduce_opts) ? &native_ropts : NULL,
      red_acc, ropts.has_where_slot, ropts.ddof, &single, &me_err);
  if (mst != ME_SUCCESS) {
    return api_from_me_error(error, mst, &me_err, UINT32_MAX, SIZE_MAX);
  }
  return api_wrap_plan(false, single, NULL, NULL, 0, out, error);
}

b2nd_exec_status_t b2nd_plan_from_graph(const b2nd_exec_graph_t *graph,
                                        const b2nd_exec_options_t *exec_opts,
                                        b2nd_plan_t **out, b2nd_exec_error_t *error) {
  if (out) {
    *out = NULL;
  }
  api_clear_error(error);
  if (!out || !graph) {
    return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                         "Invalid graph descriptor");
  }
  b2nd_exec_graph_t g = B2ND_EXEC_GRAPH_INITIALIZER;
  if (!api_copy_in(graph, graph->struct_size, B2ND_EXEC_GRAPH_V1_SIZE, &g, sizeof(g))) {
    return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                         "Invalid graph struct_size");
  }
  if (!g.nodes || !g.nnodes || g.nnodes > B2ND_EXEC_MAX_NODES || g.ninputs > B2ND_EXEC_MAX_INPUTS) {
    return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                         "Invalid graph bounds");
  }
  b2nd_exec_options_t eopts;
  b2nd_exec_status_t st = api_read_exec_options(exec_opts, &eopts, error);
  if (st != B2ND_EXEC_SUCCESS) {
    return st;
  }
  b2nd_exec_node *native = calloc(g.nnodes, sizeof(*native));
  if (!native) {
    return api_set_error(error, B2ND_EXEC_ERR_OOM, 0, 0, UINT32_MAX, SIZE_MAX,
                         "Cannot allocate graph descriptor");
  }
  for (size_t i = 0; i < g.nnodes; i++) {
    b2nd_exec_node_t n = B2ND_EXEC_NODE_INITIALIZER;
    if (!api_copy_in(&g.nodes[i], g.nodes[i].struct_size, B2ND_EXEC_NODE_V1_SIZE, &n, sizeof(n))) {
      free(native);
      return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, (uint32_t)i, SIZE_MAX,
                           "Invalid graph node struct_size");
    }
    if ((int)n.op < (int)B2ND_OP_INPUT || (int)n.op > (int)B2ND_OP_CUMULATIVE_PROD) {
      free(native);
      return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, (uint32_t)i, SIZE_MAX,
                           "Invalid graph node op");
    }
    me_dtype dt = ME_AUTO, init_dt = ME_AUTO;
    if (!api_to_me_dtype(n.dtype, &dt) || !api_to_me_dtype(n.initial_dtype, &init_dt)) {
      free(native);
      return api_set_error(error, B2ND_EXEC_ERR_SIGNATURE, 0, 0, (uint32_t)i, SIZE_MAX,
                           "Invalid graph node dtype");
    }
    native[i].struct_size = sizeof(native[i]);
    native[i].id = n.id;
    native[i].op = (b2nd_exec_op)n.op;
    memcpy(native[i].args, n.args, sizeof(native[i].args));
    native[i].nargs = n.nargs;
    native[i].slot = n.slot;
    native[i].dtype = dt;
    native[i].itemsize = n.itemsize;
    memcpy(native[i].scalar, n.scalar, sizeof(native[i].scalar));
    native[i].scalar_size = n.scalar_size;
    native[i].category = n.category == B2ND_CAPTURE_WEAK ? ME_CAPTURE_WEAK : ME_CAPTURE_TYPED;
    native[i].has_axes = n.has_axes;
    native[i].naxes = n.naxes;
    memcpy(native[i].axes, n.axes, sizeof(native[i].axes));
    native[i].keepdims = n.keepdims;
    native[i].include_initial = n.include_initial;
    native[i].binary16_scan = n.binary16_scan;
    native[i].array_statistics = n.array_statistics;
    native[i].has_initial = n.has_initial;
    native[i].initial_dtype = init_dt;
    native[i].initial_category = n.initial_category == B2ND_CAPTURE_WEAK
        ? ME_CAPTURE_WEAK : ME_CAPTURE_TYPED;
    memcpy(native[i].initial_scalar, n.initial_scalar, sizeof(native[i].initial_scalar));
    native[i].initial_size = n.initial_size;
    native[i].ddof = n.ddof;
    memcpy(native[i].function, n.function, sizeof(native[i].function));
    native[i].has_where = n.has_where;
    native[i].where = n.where;
  }

  b2nd_exec_descriptor desc = {sizeof(desc), native, g.nnodes, g.ninputs, g.root};
  me_jit_options jit_options;
  b2nd_exec_options opts = {
      sizeof(opts),
      (me_execution_policy)eopts.execution,
      eopts.inherit_environment,
      eopts.integer_powers,
      (me_casting)eopts.casting,
      (me_math_backend)eopts.math_backend,
      (me_jit_compiler)eopts.compiler,
      (me_fp_mode)eopts.fp_mode,
      (me_math_accuracy)eopts.math_accuracy,
      api_jit_options(&eopts, &jit_options)};

  me_error me_err = {0};
  bool try_single = g.disable_auto_stages;
  if (!try_single && b2nd_exec_validate_descriptor(&desc, false, &me_err) == ME_SUCCESS) {
    unsigned uses[B2ND_EXEC_MAX_NODES] = {0};
    bool has_shared_computed = false;
    for (size_t i = 0; i < desc.nnodes && !has_shared_computed; i++) {
      const b2nd_exec_node *n = &desc.nodes[i];
      for (size_t a = 0; a < n->nargs; a++) {
        uint32_t arg = n->args[a];
        if (arg < desc.nnodes && ++uses[arg] > 1 && desc.nodes[arg].nargs > 0) {
          has_shared_computed = true;
          break;
        }
      }
      if (!has_shared_computed && n->has_where && n->where < desc.nnodes) {
        if (++uses[n->where] > 1 && desc.nodes[n->where].nargs > 0) {
          has_shared_computed = true;
        }
      }
    }
    try_single = !has_shared_computed || desc.nodes[desc.root].has_where;
  }
  if (try_single) {
    b2nd_exec_plan *single = NULL;
    me_status mst = b2nd_exec_prepare(&desc, &opts, &single, &me_err);
    free(native);
    if (mst != ME_SUCCESS) {
      return api_from_me_error(error, mst, &me_err, UINT32_MAX, SIZE_MAX);
    }
    return api_wrap_plan(false, single, NULL, NULL, 0, out, error);
  }

  b2nd_exec_staged_plan *staged = NULL;
  b2nd_exec_stage_diagnostic diag = {SIZE_MAX, UINT32_MAX};
  me_status mst = b2nd_exec_staged_prepare_ex(&desc, &opts, &staged, &diag, &me_err);
  free(native);
  if (mst != ME_SUCCESS) {
    return api_from_me_error(error, mst, &me_err, diag.node, diag.stage);
  }
  return api_wrap_plan(true, NULL, staged, NULL, 0, out, error);
}

b2nd_exec_status_t b2nd_plan_compose(const b2nd_stage_binding_t *stages, size_t nstages,
                                     size_t ninputs, b2nd_plan_t **out,
                                     b2nd_exec_error_t *error) {
  if (out) {
    *out = NULL;
  }
  api_clear_error(error);
  if (!out || !stages || !nstages || nstages > B2ND_EXEC_MAX_STAGES ||
      ninputs > B2ND_EXEC_MAX_INPUTS) {
    return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                         "Invalid stage composition bounds");
  }
  b2nd_exec_stage_spec flat[B2ND_EXEC_MAX_STAGES] = {{0}};
  int *storage = calloc(B2ND_EXEC_MAX_STAGES * B2ND_EXEC_MAX_INPUTS, sizeof(int));
  b2nd_plan_t **retained = calloc(nstages, sizeof(*retained));
  if (!storage || !retained) {
    free(storage);
    free(retained);
    return api_set_error(error, B2ND_EXEC_ERR_OOM, 0, 0, UINT32_MAX, SIZE_MAX,
                         "Cannot allocate stage composition tables");
  }
  size_t flat_count = 0;
  size_t stage_final[B2ND_EXEC_MAX_STAGES] = {0};
  for (size_t s = 0; s < nstages; s++) {
    b2nd_stage_binding_t b = B2ND_STAGE_BINDING_INITIALIZER;
    if (!api_copy_in(&stages[s], stages[s].struct_size, B2ND_STAGE_BINDING_V1_SIZE,
                     &b, sizeof(b)) || !b.plan) {
      free(storage);
      free(retained);
      return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, s,
                           "Invalid stage binding entry");
    }
    retained[s] = (b2nd_plan_t *)b.plan;
    b2nd_plan_info_t cinfo = B2ND_PLAN_INFO_INITIALIZER;
    if (b2nd_plan_describe(b.plan, &cinfo) != B2ND_EXEC_SUCCESS ||
        (cinfo.ninputs && !b.sources)) {
      free(storage);
      free(retained);
      return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, b.node, s,
                           "Invalid stage plan or missing sources");
    }
    for (size_t i = 0; i < cinfo.ninputs; i++) {
      int src = b.sources[i];
      if (src >= 0 && (size_t)src >= s) {
        free(storage);
        free(retained);
        return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, b.node, s,
                             "Forward or cyclic stage binding");
      }
      if (src < 0) {
        size_t slot = (size_t)(-(int64_t)src - 1);
        if (slot >= ninputs) {
          free(storage);
          free(retained);
          return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, b.node, s,
                               "Invalid external stage binding");
        }
      }
    }
    if (!b.plan->is_staged) {
      if (flat_count == B2ND_EXEC_MAX_STAGES) {
        free(storage);
        free(retained);
        return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, b.node, s,
                             "Flattened stage count exceeds limit");
      }
      int *dst = storage + flat_count * B2ND_EXEC_MAX_INPUTS;
      for (size_t i = 0; i < cinfo.ninputs; i++) {
        int src = b.sources[i];
        dst[i] = src >= 0 ? (int)stage_final[src] : src;
      }
      flat[flat_count].plan = b.plan->single;
      flat[flat_count].sources = cinfo.ninputs ? dst : NULL;
      flat[flat_count].node = b.node;
      stage_final[s] = flat_count++;
    } else {
      size_t base_flat = flat_count;
      size_t child_cnt = b2nd_exec_staged_count(b.plan->staged);
      if (!child_cnt || flat_count + child_cnt > B2ND_EXEC_MAX_STAGES) {
        free(storage);
        free(retained);
        return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, b.node, s,
                             "Flattened stage count exceeds limit");
      }
      for (size_t k = 0; k < child_cnt; k++) {
        const b2nd_exec_plan *sub_plan = NULL;
        const int *sub_src = NULL;
        size_t sub_ninputs = 0;
        uint32_t sub_node = 0;
        if (b2nd_exec_staged_child(b.plan->staged, k, &sub_plan, &sub_src,
                                   &sub_ninputs, &sub_node) != ME_SUCCESS) {
          free(storage);
          free(retained);
          return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, b.node, s,
                               "Cannot inspect nested stage child");
        }
        int *dst = storage + flat_count * B2ND_EXEC_MAX_INPUTS;
        for (size_t i = 0; i < sub_ninputs; i++) {
          int ss = sub_src[i];
          if (ss >= 0) {
            dst[i] = (int)(base_flat + (size_t)ss);
          } else {
            size_t ext = (size_t)(-(int64_t)ss - 1);
            if (ext >= cinfo.ninputs) {
              free(storage);
              free(retained);
              return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, b.node, s,
                                   "Invalid nested stage external binding");
            }
            int mapped = b.sources[ext];
            dst[i] = mapped >= 0 ? (int)stage_final[mapped] : mapped;
          }
        }
        flat[flat_count].plan = sub_plan;
        flat[flat_count].sources = sub_ninputs ? dst : NULL;
        flat[flat_count].node = sub_node;
        flat_count++;
      }
      stage_final[s] = flat_count - 1;
    }
  }
  b2nd_exec_staged_plan *staged = NULL;
  b2nd_exec_stage_diagnostic diag = {SIZE_MAX, UINT32_MAX};
  me_error me_err = {0};
  me_status mst = b2nd_exec_staged_assemble_ex(flat, flat_count, ninputs, &staged,
                                                &diag, &me_err);
  free(storage);
  if (mst != ME_SUCCESS) {
    free(retained);
    return api_from_me_error(error, mst, &me_err, diag.node, diag.stage);
  }
  return api_wrap_plan(true, NULL, staged, retained, nstages, out, error);
}

b2nd_exec_status_t b2nd_plan_describe(const b2nd_plan_t *plan, b2nd_plan_info_t *out) {
  if (!plan || !out || out->struct_size < B2ND_PLAN_INFO_V1_SIZE) {
    return B2ND_EXEC_ERR_INVALID_ARG;
  }
  b2nd_exec_plan_info native = {0};
  me_status mst;
  size_t nstages = 1;
  b2nd_exec_op root_op = B2ND_EXEC_INPUT;
  if (plan->is_staged) {
    nstages = b2nd_exec_staged_count(plan->staged);
    mst = b2nd_exec_staged_plan_describe(plan->staged, &native);
    if (mst == ME_SUCCESS && nstages > 0) {
      const b2nd_exec_plan *final_child = NULL;
      const int *src = NULL;
      size_t cnt = 0;
      uint32_t node = 0;
      if (b2nd_exec_staged_child(plan->staged, nstages - 1, &final_child,
                                 &src, &cnt, &node) == ME_SUCCESS) {
        root_op = b2nd_exec_plan_root_op(final_child);
      }
    }
  } else {
    mst = b2nd_exec_describe(plan->single, &native);
    root_op = b2nd_exec_plan_root_op(plan->single);
  }
  if (mst != ME_SUCCESS) {
    return me_to_api_status(mst);
  }
  b2nd_plan_info_t local;
  api_fill_plan_info(&native, nstages, root_op, &local);
  if (plan->is_staged) {
    local.plan_metadata_bytes += sizeof(*plan) + plan->nretained * sizeof(*plan->retained);
  } else {
    local.plan_metadata_bytes += sizeof(*plan);
  }
  api_copy_out(&local, sizeof(local), B2ND_PLAN_INFO_V1_SIZE, out, out->struct_size);
  return B2ND_EXEC_SUCCESS;
}

b2nd_exec_status_t b2nd_plan_describe_stage(const b2nd_plan_t *plan, size_t stage,
                                            b2nd_plan_info_t *out, int *sources,
                                            size_t sources_cap, size_t *ninputs_out,
                                            uint32_t *node_out) {
  if (!plan) {
    return B2ND_EXEC_ERR_INVALID_ARG;
  }
  if (out && out->struct_size < B2ND_PLAN_INFO_V1_SIZE) {
    return B2ND_EXEC_ERR_INVALID_ARG;
  }
  const b2nd_exec_plan *child = NULL;
  const int *child_sources = NULL;
  size_t child_ninputs = 0;
  uint32_t child_node = UINT32_MAX;
  int default_sources[B2ND_EXEC_MAX_INPUTS];
  if (!plan->is_staged) {
    if (stage != 0) {
      return B2ND_EXEC_ERR_INVALID_ARG;
    }
    b2nd_exec_plan_info info = {0};
    if (b2nd_exec_describe(plan->single, &info) != ME_SUCCESS) {
      return B2ND_EXEC_ERR_INVALID_ARG;
    }
    child = plan->single;
    child_ninputs = info.ninputs;
    for (size_t i = 0; i < child_ninputs; i++) {
      default_sources[i] = -1 - (int)i;
    }
    child_sources = default_sources;
  } else {
    if (b2nd_exec_staged_child(plan->staged, stage, &child, &child_sources,
                               &child_ninputs, &child_node) != ME_SUCCESS) {
      return B2ND_EXEC_ERR_INVALID_ARG;
    }
  }
  if ((sources_cap && !sources) || (sources && sources_cap < child_ninputs)) {
    return B2ND_EXEC_ERR_INVALID_ARG;
  }
  if (sources && child_ninputs) {
    memcpy(sources, child_sources, child_ninputs * sizeof(int));
  }
  if (ninputs_out) {
    *ninputs_out = child_ninputs;
  }
  if (node_out) {
    *node_out = child_node;
  }
  if (out) {
    b2nd_exec_plan_info info = {0};
    me_status mst = b2nd_exec_describe(child, &info);
    if (mst != ME_SUCCESS) {
      return me_to_api_status(mst);
    }
    b2nd_plan_info_t local;
    api_fill_plan_info(&info, 1, b2nd_exec_plan_root_op(child), &local);
    api_copy_out(&local, sizeof(local), B2ND_PLAN_INFO_V1_SIZE, out, out->struct_size);
  }
  return B2ND_EXEC_SUCCESS;
}

void b2nd_plan_free(b2nd_plan_t *plan) {
  if (!plan) {
    return;
  }
#if defined(_MSC_VER) && !defined(__clang__)
  if (_InterlockedDecrement((long volatile *)&plan->refcount) != 0) {
    return;
  }
#else
  if (__atomic_sub_fetch(&plan->refcount, 1, __ATOMIC_ACQ_REL) != 0) {
    return;
  }
#endif
  if (plan->is_staged) {
    b2nd_exec_staged_plan_free(plan->staged);
  } else {
    b2nd_exec_plan_free(plan->single);
  }
  for (size_t i = 0; i < plan->nretained; i++) {
    b2nd_plan_free(plan->retained[i]);
  }
  free(plan->retained);
  free(plan);
}

b2nd_exec_status_t b2nd_schedule_create(const b2nd_plan_t *plan,
                                        const b2nd_exec_input_meta_t *inputs, size_t ninputs,
                                        const b2nd_schedule_options_t *options,
                                        b2nd_schedule_t **out, b2nd_exec_error_t *error) {
  if (out) {
    *out = NULL;
  }
  api_clear_error(error);
  if (!out || !plan || (ninputs && !inputs) || ninputs > B2ND_EXEC_MAX_INPUTS) {
    return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                         "Invalid schedule specialization arguments");
  }
  b2nd_schedule_options_t sopts = B2ND_SCHEDULE_OPTIONS_INITIALIZER;
  if (options) {
    if (!api_copy_in(options, options->struct_size, B2ND_SCHEDULE_OPTIONS_V1_SIZE,
                     &sopts, sizeof(sopts))) {
      return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Invalid schedule options struct_size");
    }
  }
  if (sopts.complex_contraction > 10 || (sopts.complex_contraction & 3) == 3 ||
      sopts.complex_map_contraction > 26 || (sopts.complex_map_contraction & 15) > 10 ||
      (sopts.complex_map_contraction & 3) == 3) {
    return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                         "Invalid complex product contraction");
  }
  b2nd_exec_input_meta meta[B2ND_EXEC_MAX_INPUTS] = {{0}};
  for (size_t i = 0; i < ninputs; i++) {
    b2nd_exec_input_meta_t m = B2ND_EXEC_INPUT_META_INITIALIZER;
    if (!api_copy_in(&inputs[i], inputs[i].struct_size, B2ND_EXEC_INPUT_META_V1_SIZE,
                     &m, sizeof(m))) {
      return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Invalid input metadata struct_size");
    }
    me_dtype dt = ME_AUTO;
    if (!api_to_me_dtype(m.dtype, &dt)) {
      return api_set_error(error, B2ND_EXEC_ERR_SIGNATURE, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Invalid input metadata dtype");
    }
    meta[i].dtype = dt;
    meta[i].itemsize = m.itemsize ? m.itemsize : b2nd_numeric_width(m.dtype);
    meta[i].ndim = m.ndim;
    if (m.ndim <= B2ND_EXEC_MAX_RANK) {
      memcpy(meta[i].shape, m.shape, m.ndim * sizeof(int64_t));
    }
  }
  b2nd_schedule_t *sched = calloc(1, sizeof(*sched));
  if (!sched) {
    return api_set_error(error, B2ND_EXEC_ERR_OOM, 0, 0, UINT32_MAX, SIZE_MAX,
                         "Cannot allocate execution schedule");
  }
  sched->automatic = sopts.tile_items == 0 && !sopts.partition_spec;
  if (sched->automatic) {
    b2nd_plan_info_t info = B2ND_PLAN_INFO_INITIALIZER;
    if (b2nd_plan_describe(plan, &info) != B2ND_EXEC_SUCCESS) {
      free(sched);
      return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Cannot describe automatic schedule plan");
    }
    size_t width = info.map_itemsize, rank = 0;
    for (size_t i = 0; i < ninputs; i++) {
      if (meta[i].ndim > rank) rank = meta[i].ndim;
      if (meta[i].itemsize > SIZE_MAX - width) {
        free(sched);
        return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                             "Automatic schedule width overflow");
      }
      width += meta[i].itemsize;
    }
    size_t target = info.reduction ? 4096 : 65536;
    size_t fit = width ? sopts.max_mapped_bytes / 32 / width : target;
    sopts.tile_items = fit < target ? fit : target;
    if (!sopts.tile_items) sopts.tile_items = 1;
    /* Explicitly naming every axis still reduces the entire domain. */
    sopts.pairwise_sum = sopts.pairwise_sum && !plan->is_staged && !info.has_where &&
        (!info.has_axes || info.naxes == rank) &&
        (info.reducer == B2ND_REDUCTION_SUM || info.reducer == B2ND_REDUCTION_MEAN) &&
        (info.dtype == B2ND_DTYPE_FLOAT32 || info.dtype == B2ND_DTYPE_FLOAT64) &&
        info.map_dtype == info.dtype;
    if (sopts.pairwise_sum && sopts.tile_items >= 128) {
      size_t power = 128;
      while (power <= sopts.tile_items / 2) power *= 2;
      sopts.tile_items = power;
    }
  }
  me_error me_err = {0};
  if (sopts.partition_spec) {
    if (plan->is_staged) {
      free(sched);
      return api_set_error(error, B2ND_EXEC_ERR_UNSUPPORTED, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Partition schedules are not supported on multi-stage plans");
    }
    if (sopts.pairwise_sum) {
      free(sched);
      return api_set_error(error, B2ND_EXEC_ERR_UNSUPPORTED, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Pairwise sum is not supported on partition schedules");
    }
    b2nd_partition_spec_t pspec = B2ND_PARTITION_SPEC_INITIALIZER;
    if (!api_copy_in(sopts.partition_spec, sopts.partition_spec->struct_size,
                     B2ND_PARTITION_SPEC_V1_SIZE, &pspec, sizeof(pspec))) {
      free(sched);
      return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Invalid partition specification struct_size");
    }
    b2nd_exec_partition_spec native_spec = {0};
    native_spec.struct_size = sizeof(native_spec);
    native_spec.ndim = pspec.ndim;
    if (pspec.ndim <= B2ND_EXEC_MAX_RANK) {
      memcpy(native_spec.domain, pspec.domain, sizeof(native_spec.domain));
      memcpy(native_spec.partitions, pspec.partitions, sizeof(native_spec.partitions));
      memcpy(native_spec.sel_start, pspec.sel_start, sizeof(native_spec.sel_start));
      memcpy(native_spec.sel_stop, pspec.sel_stop, sizeof(native_spec.sel_stop));
      memcpy(native_spec.sel_step, pspec.sel_step, sizeof(native_spec.sel_step));
      memcpy(native_spec.chunk_shape, pspec.chunk_shape, sizeof(native_spec.chunk_shape));
    }
    native_spec.has_selection = pspec.has_selection;
    native_spec.independent_rows = pspec.independent_rows;
    me_status mst = b2nd_exec_specialize_partitions(
        plan->single, ninputs ? meta : NULL, ninputs, &native_spec,
        sopts.max_mapped_bytes, &sched->single, &me_err);
    if (mst != ME_SUCCESS) {
      free(sched);
      return api_from_me_error(error, mst, &me_err, UINT32_MAX, SIZE_MAX);
    }
    sched->is_partition = true;
  } else if (plan->is_staged) {
    if (sopts.pairwise_sum) {
      free(sched);
      return api_set_error(error, B2ND_EXEC_ERR_UNSUPPORTED, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Pairwise sum is not supported on multi-stage schedules");
    }
    b2nd_exec_stage_diagnostic diag = {SIZE_MAX, UINT32_MAX};
    me_status mst = b2nd_exec_staged_specialize_ex(
        plan->staged, ninputs ? meta : NULL, ninputs, sopts.tile_items,
        sopts.max_mapped_bytes, sopts.max_intermediate_bytes,
        &sched->staged, &diag, &me_err);
    if (mst != ME_SUCCESS) {
      free(sched);
      return api_from_me_error(error, mst, &me_err, diag.node, diag.stage);
    }
    sched->is_staged = true;
  } else {
    me_status mst = b2nd_exec_specialize_ex(
        plan->single, ninputs ? meta : NULL, ninputs, sopts.tile_items,
        sopts.max_mapped_bytes, sopts.pairwise_sum, &sched->single, &me_err);
    if (mst != ME_SUCCESS) {
      free(sched);
      return api_from_me_error(error, mst, &me_err, UINT32_MAX, SIZE_MAX);
    }
    b2nd_exec_set_complex_contraction(sched->single, sopts.complex_contraction | ((unsigned)sopts.complex_map_contraction << 4));
  }
  api_plan_retain(plan);
  sched->owner = plan;
  sched->ninputs = ninputs;
  if (ninputs) {
    memcpy(sched->inputs, meta, ninputs * sizeof(meta[0]));
  }
  *out = sched;
  return B2ND_EXEC_SUCCESS;
}

b2nd_exec_status_t b2nd_schedule_describe(const b2nd_schedule_t *schedule,
                                          b2nd_schedule_info_t *out) {
  if (!schedule || !out || out->struct_size < B2ND_SCHEDULE_INFO_V1_SIZE) {
    return B2ND_EXEC_ERR_INVALID_ARG;
  }
  b2nd_plan_info_t pinfo = B2ND_PLAN_INFO_INITIALIZER;
  if (b2nd_plan_describe(schedule->owner, &pinfo) != B2ND_EXEC_SUCCESS) {
    return B2ND_EXEC_ERR_INVALID_ARG;
  }
  b2nd_schedule_info_t local;
  if (!schedule->is_staged) {
    b2nd_exec_schedule_info sinfo = {0};
    me_status mst = b2nd_exec_describe_schedule(schedule->single, &sinfo);
    if (mst != ME_SUCCESS) {
      return me_to_api_status(mst);
    }
    api_fill_sched_info(&sinfo, 1, 0, pinfo.dtype, pinfo.itemsize,
                        schedule->is_partition, &local);
    api_copy_out(&local, sizeof(local), B2ND_SCHEDULE_INFO_V1_SIZE, out, out->struct_size);
    return B2ND_EXEC_SUCCESS;
  }

  size_t nstages = pinfo.nstages;
  size_t intermediate_bytes = 0;
  b2nd_exec_stage_info last_sinfo = {0};
  for (size_t s = 0; s < nstages; s++) {
    b2nd_exec_stage_info sinfo = {0};
    if (b2nd_exec_staged_describe(schedule->staged, s, &sinfo) != ME_SUCCESS) {
      return B2ND_EXEC_ERR_INVALID_ARG;
    }
    if (s + 1 < nstages) {
      intermediate_bytes += sinfo.output_bytes;
    }
    last_sinfo = sinfo;
  }
  api_fill_sched_info(&last_sinfo.schedule, nstages, intermediate_bytes,
                      pinfo.dtype, pinfo.itemsize, false, &local);
  local.schedule_metadata_bytes += sizeof(*schedule);
  api_copy_out(&local, sizeof(local), B2ND_SCHEDULE_INFO_V1_SIZE, out, out->struct_size);
  return B2ND_EXEC_SUCCESS;
}

b2nd_exec_status_t b2nd_schedule_describe_stage(const b2nd_schedule_t *schedule,
                                                size_t stage,
                                                b2nd_stage_info_t *info,
                                                b2nd_plan_info_t *plan_out,
                                                b2nd_schedule_info_t *sched_out) {
  if (!schedule ||
      (info && info->struct_size < B2ND_STAGE_INFO_V1_SIZE) ||
      (plan_out && plan_out->struct_size < B2ND_PLAN_INFO_V1_SIZE) ||
      (sched_out && sched_out->struct_size < B2ND_SCHEDULE_INFO_V1_SIZE)) {
    return B2ND_EXEC_ERR_INVALID_ARG;
  }
  b2nd_plan_info_t pinfo = B2ND_PLAN_INFO_INITIALIZER;
  if (b2nd_plan_describe(schedule->owner, &pinfo) != B2ND_EXEC_SUCCESS ||
      stage >= pinfo.nstages) {
    return B2ND_EXEC_ERR_INVALID_ARG;
  }
  b2nd_stage_info_t st_local = B2ND_STAGE_INFO_INITIALIZER;
  b2nd_plan_info_t plan_local = B2ND_PLAN_INFO_INITIALIZER;
  b2nd_schedule_info_t sched_local = B2ND_SCHEDULE_INFO_INITIALIZER;
  if (!schedule->is_staged) {
    b2nd_exec_schedule_info sinfo = {0};
    me_status mst = b2nd_exec_describe_schedule(schedule->single, &sinfo);
    if (mst != ME_SUCCESS) {
      return me_to_api_status(mst);
    }
    st_local.node = UINT32_MAX;
    st_local.last_consumer = SIZE_MAX;
    st_local.output_bytes = sinfo.output_items * pinfo.itemsize;
    plan_local = pinfo;
    api_fill_sched_info(&sinfo, 1, 0, pinfo.dtype, pinfo.itemsize,
                        schedule->is_partition, &sched_local);
  } else {
    b2nd_exec_stage_info sinfo = {0};
    if (b2nd_exec_staged_describe(schedule->staged, stage, &sinfo) != ME_SUCCESS) {
      return B2ND_EXEC_ERR_INVALID_ARG;
    }
    const b2nd_exec_plan *child = NULL;
    const int *src = NULL;
    size_t cnt = 0;
    uint32_t node = UINT32_MAX;
    b2nd_exec_op child_op = B2ND_EXEC_INPUT;
    if (b2nd_exec_staged_child(schedule->owner->staged, stage, &child, &src, &cnt, &node) == ME_SUCCESS) {
      child_op = b2nd_exec_plan_root_op(child);
    }
    st_local.node = sinfo.node;
    st_local.last_consumer = sinfo.last_consumer;
    st_local.output_bytes = sinfo.output_bytes;
    api_fill_plan_info(&sinfo.plan, 1, child_op, &plan_local);
    api_fill_sched_info(&sinfo.schedule, 1, 0, plan_local.dtype,
                        plan_local.itemsize, false, &sched_local);
  }
  if (info) {
    api_copy_out(&st_local, sizeof(st_local), B2ND_STAGE_INFO_V1_SIZE, info, info->struct_size);
  }
  if (plan_out) {
    api_copy_out(&plan_local, sizeof(plan_local), B2ND_PLAN_INFO_V1_SIZE,
                 plan_out, plan_out->struct_size);
  }
  if (sched_out) {
    api_copy_out(&sched_local, sizeof(sched_local), B2ND_SCHEDULE_INFO_V1_SIZE,
                 sched_out, sched_out->struct_size);
  }
  return B2ND_EXEC_SUCCESS;
}

void b2nd_schedule_free(b2nd_schedule_t *schedule) {
  if (!schedule) {
    return;
  }
  if (schedule->is_staged) {
    b2nd_exec_staged_schedule_free(schedule->staged);
  } else {
    b2nd_exec_schedule_free(schedule->single);
  }
  b2nd_plan_free((b2nd_plan_t *)schedule->owner);
  free(schedule);
}

static b2nd_exec_status_t api_array_meta(const b2nd_array_t *arr, b2nd_exec_input_meta_t *out,
                                         b2nd_exec_error_t *error) {
  if (!arr || !arr->sc || arr->ndim < 0 || arr->ndim > B2ND_EXEC_MAX_RANK) {
    return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                         "Invalid b2nd_array_t operand");
  }
  me_dtype dt;
  bool native;
  if (arr->dtype_format != DTYPE_NUMPY_FORMAT || arr->sc->typesize <= 0 ||
      !b2nd_storage_dtype(arr->dtype, (size_t)arr->sc->typesize, &dt, &native)) {
    return api_set_error(error, B2ND_EXEC_ERR_UNSUPPORTED, 0, 0, UINT32_MAX, SIZE_MAX,
                         "Unsupported b2nd_array_t dtype metadata");
  }
  if (!native) {
    return api_set_error(error, B2ND_EXEC_ERR_UNSUPPORTED, 0, 0, UINT32_MAX, SIZE_MAX,
                         "Non-native endian b2nd_array_t is not supported");
  }
  *out = (b2nd_exec_input_meta_t)B2ND_EXEC_INPUT_META_INITIALIZER;
  out->dtype = me_to_api_dtype(dt);
  out->itemsize = (size_t)arr->sc->typesize;
  out->ndim = (size_t)arr->ndim;
  for (int d = 0; d < arr->ndim; d++) {
    out->shape[d] = arr->shape[d];
  }
  return B2ND_EXEC_SUCCESS;
}

typedef struct {
  void *user_context;
  b2nd_source_read_fn read;
  b2nd_sink_write_fn write;
} api_cb_ctx;

static me_status api_source_trampoline(void *context, const size_t *indices, size_t count,
                                       me_mut_buffer dst, me_error *error) {
  const api_cb_ctx *cb = context;
  b2nd_exec_error_t pub_err = B2ND_EXEC_ERROR_INITIALIZER;
  b2nd_exec_status_t st = cb->read(cb->user_context, indices, count,
                                    dst.data, dst.capacity, &pub_err);
  if (st != B2ND_EXEC_SUCCESS) {
    if (error) {
      *error = (me_error){0};
      error->status = api_to_me_status(st);
      error->line = pub_err.line;
      error->column = pub_err.column;
      snprintf(error->message, sizeof(error->message), "%s",
               pub_err.message[0] ? pub_err.message : "Source callback error");
    }
    return api_to_me_status(st);
  }
  return ME_SUCCESS;
}

static me_status api_sink_trampoline(void *context, size_t offset_items, size_t count,
                                     me_buffer src, me_error *error) {
  const api_cb_ctx *cb = context;
  b2nd_exec_error_t pub_err = B2ND_EXEC_ERROR_INITIALIZER;
  b2nd_exec_status_t st = cb->write(cb->user_context, offset_items, count,
                                     src.data, src.capacity, &pub_err);
  if (st != B2ND_EXEC_SUCCESS) {
    if (error) {
      *error = (me_error){0};
      error->status = api_to_me_status(st);
      error->line = pub_err.line;
      error->column = pub_err.column;
      snprintf(error->message, sizeof(error->message), "%s",
               pub_err.message[0] ? pub_err.message : "Sink callback error");
    }
    return api_to_me_status(st);
  }
  return ME_SUCCESS;
}

static bool api_admit_array_metadata(const b2nd_array_t *arr, const b2nd_exec_input_meta *expected,
                                     b2nd_exec_status_t *reject_kind) {
  b2nd_exec_input_meta_t got;
  b2nd_exec_error_t dummy = B2ND_EXEC_ERROR_INITIALIZER;
  if (!arr || !arr->sc || arr->ndim < 0 || arr->ndim > B2ND_EXEC_MAX_RANK) {
    *reject_kind = B2ND_EXEC_ERR_INVALID_ARG;
    return false;
  }
  if (api_array_meta(arr, &got, &dummy) != B2ND_EXEC_SUCCESS ||
      got.dtype != me_to_api_dtype(expected->dtype) || got.itemsize != expected->itemsize ||
      got.ndim != expected->ndim || arr->sc->typesize != (int32_t)expected->itemsize ||
      (expected->itemsize > 8 && expected->dtype != ME_COMPLEX128 &&
       expected->dtype != ME_STRING && expected->dtype != ME_BYTES) ||
      (!arr->sc->frame && arr->sc->nchunks && !arr->sc->data) ||
      (arr->sc->frame && ((const blosc2_frame_s *)arr->sc->frame)->schunk != arr->sc) ||
      arr->sc->compcode >= BLOSC_LAST_CODEC) {
    *reject_kind = B2ND_EXEC_ERR_UNSUPPORTED;
    return false;
  }
  for (size_t d = 0; d < expected->ndim; d++) {
    if (arr->shape[d] != expected->shape[d]) {
      *reject_kind = B2ND_EXEC_ERR_INVALID_ARG;
      return false;
    }
  }
  blosc2_dparams dparams;
  if (!arr->sc->dctx || blosc2_ctx_get_dparams(arr->sc->dctx, &dparams) < 0 || dparams.postfilter) {
    *reject_kind = B2ND_EXEC_ERR_UNSUPPORTED;
    return false;
  }
  for (size_t f = 0; f < BLOSC2_MAX_FILTERS; f++) {
    if (!b2nd_exec_storage_input_filter_supported(arr->sc->filters[f])) {
      *reject_kind = B2ND_EXEC_ERR_UNSUPPORTED;
      return false;
    }
  }
  return true;
}

static bool api_admit_sink_array_metadata(const b2nd_array_t *arr, const b2nd_plan_info_t *pinfo,
                                          const b2nd_schedule_info_t *sinfo) {
  b2nd_exec_input_meta_t got;
  b2nd_exec_error_t dummy = B2ND_EXEC_ERROR_INITIALIZER;
  if (!arr || !arr->sc || arr->ndim < 1 || (size_t)arr->ndim != sinfo->output_ndim ||
      !pinfo->itemsize || (pinfo->itemsize > 8 && pinfo->dtype != B2ND_DTYPE_COMPLEX128 &&
                           pinfo->dtype != B2ND_DTYPE_STRING && pinfo->dtype != B2ND_DTYPE_BYTES) ||
      api_array_meta(arr, &got, &dummy) != B2ND_EXEC_SUCCESS ||
      got.dtype != pinfo->dtype || got.itemsize != pinfo->itemsize ||
      (arr->sc->frame && ((const blosc2_frame_s *)arr->sc->frame)->schunk != arr->sc) ||
      !arr->sc->cctx) {
    return false;
  }
  for (int d = 0; d < arr->ndim; d++) {
    if (arr->shape[d] != sinfo->output_shape[d]) {
      return false;
    }
  }
  blosc2_dparams dparams;
  if (!arr->sc->dctx || blosc2_ctx_get_dparams(arr->sc->dctx, &dparams) < 0 || dparams.postfilter) {
    return false;
  }
  blosc2_cparams cparams;
  if (blosc2_ctx_get_cparams(arr->sc->cctx, &cparams) < 0 || cparams.prefilter != NULL ||
      cparams.use_dict != 0 || cparams.compcode >= BLOSC_LAST_CODEC) {
    return false;
  }
  for (size_t f = 0; f < BLOSC2_MAX_FILTERS; f++) {
    if (!b2nd_compute_filter(cparams.filters[f])) {
      return false;
    }
  }
  return true;
}

bool b2nd_array_may_alias(const b2nd_array_t *input, const b2nd_array_t *output) {
  return input->sc == output->sc ||
         frame_storage_may_alias((const blosc2_frame_s *)input->sc->frame,
                                 (const blosc2_frame_s *)output->sc->frame);
}

int b2nd_store_view(const b2nd_view_t *v, b2nd_array_t *array, b2nd_gather_fn read,
                    bool flat_chunks, b2nd_array_t *out, size_t cache_bytes, size_t *decodes,
                    unsigned *cast_flags) {
  if (decodes) *decodes = 0;
  if (cast_flags) *cast_flags = 0;
  if (!v || !out || !out->sc ||
      v->ndim != (size_t)out->ndim || v->ndim > B2ND_MAX_DIM || out->sc->typesize <= 0 ||
      (array && (!array->sc || read || b2nd_array_may_alias(array, out))))
    return BLOSC2_ERROR_INVALID_PARAM;
  bound_view bound = {.view = *v};
  if (!bound_layout(&bound, array) || bound.items != (uint64_t)out->nitems)
    return BLOSC2_ERROR_INVALID_PARAM;
  size_t width = v->itemsize, record = array ? bound.record : width;
  size_t dest = (size_t)out->sc->typesize, widest = width > dest ? width : dest;
  bool native = true, cast = v->dtype != B2ND_DTYPE_BYTES;
  char from = 0, to = 0;
  if (cast) {
    b2nd_storage_width(v->dtype, &from);
    const char *dt = out->dtype;
    if (dt && dt[0] && ((dest == 2 && !strcmp(dt+1, "f2")) ||
        (sizeof(long double) == 16 && ((dest == 16 && !strcmp(dt+1, "f16")) ||
                                      (dest == 32 && !strcmp(dt+1, "c32")))))) {
      uint16_t one = 1;
      if (dt[0] != '=' && dt[0] != '<' && dt[0] != '>') return BLOSC2_ERROR_INVALID_PARAM;
      native = dt[0] == '=' || dt[0] == (*(uint8_t *)&one ? '<' : '>');
      to = dt[1];
    } else {
      me_dtype type = ME_AUTO;
      if (!b2nd_storage_dtype(dt, dest, &type, &native) || !b2nd_numeric_width(type))
        return BLOSC2_ERROR_INVALID_PARAM;
      to = b2nd_numeric_kinds[type];
    }
  } else if (width != dest || v->byte_order) return BLOSC2_ERROR_INVALID_PARAM;
  if (read && v->offset % record) return BLOSC2_ERROR_INVALID_PARAM;
  bool aligned = array && bound.linear && array->ndim == out->ndim && width == record &&
                 !flat_chunks && !v->offset && !v->byte_order && out->ndim;
  int64_t grid[B2ND_MAX_DIM], start[B2ND_MAX_DIM], stop[B2ND_MAX_DIM], shape[B2ND_MAX_DIM];
  size_t chunks = 1, max_items = 1;
  for (int d = 0; d < out->ndim; ++d) {
    if (v->shape[d] != out->shape[d] || (read && v->strides[d] % (int64_t)record))
      return BLOSC2_ERROR_INVALID_PARAM;
    if (!bound.items) continue;
    if (out->chunkshape[d] <= 0 || out->blockshape[d] <= 0) return BLOSC2_ERROR_INVALID_PARAM;
    grid[d] = 1 + (out->shape[d]-1) / out->chunkshape[d];
    if (aligned && (array->shape[d] != out->shape[d] || array->chunkshape[d] != out->chunkshape[d] ||
                    array->blockshape[d] != out->blockshape[d] || out->chunkshape[d] % out->blockshape[d]))
      aligned = false;
    chunks *= (size_t)grid[d];
    max_items *= (size_t)(out->shape[d] < out->chunkshape[d] ? out->shape[d] : out->chunkshape[d]);
  }
  if (!bound.items) return 0;
  if (flat_chunks && v->ndim) {
    /* A flat span can cross row boundaries only in a single-stride view. */
    int64_t step = v->strides[v->ndim - 1];
    size_t items = 1;
    uint64_t last;
    if (!view_add64(v->offset, step, bound.items - 1, &last)) return BLOSC2_ERROR_INVALID_PARAM;
    for (size_t d = v->ndim; d-- > 0;) {
      if (v->shape[d] > 1 &&
          ((step < 0) != (v->strides[d] < 0) ||
           (uint64_t)v->strides[d] != items * (uint64_t)step))
        return BLOSC2_ERROR_INVALID_PARAM;
      items *= (size_t)v->shape[d];
    }
  }
  if (chunks != (uint64_t)out->sc->nchunks || max_items > BLOSC2_MAX_BUFFERSIZE / widest)
    return BLOSC2_ERROR_INVALID_PARAM;
  b2nd_field_reader_t *reader = NULL;
  if (array) {
    int rc = b2nd_field_reader_open_bulk(array, v->offset % record, width, cache_bytes, &reader);
    if (rc < 0) return rc;
  }
  uint8_t *buffer = malloc(max_items * widest);
  size_t direct = 0;
  int rc = buffer ? 0 : BLOSC2_ERROR_MEMORY_ALLOC;
  for (size_t chunk = 0; rc >= 0 && chunk < chunks; chunk++) {
    size_t index = chunk, n = 1, stride = 1, first = 0;
    bool dense = cast && !array && !read && !flat_chunks && !bound.swap;
    uint64_t base = v->offset;
    for (int d = out->ndim; d-- > 0;) {
      start[d] = (int64_t)(index % grid[d]) * out->chunkshape[d];
      index /= grid[d];
      int64_t left = out->shape[d] - start[d];
      shape[d] = left < out->chunkshape[d] ? left : out->chunkshape[d];
      stop[d] = start[d] + shape[d];
      base += (uint64_t)start[d] * (uint64_t)v->strides[d];
      first += (size_t)start[d] * stride;
      stride *= (size_t)out->shape[d];
      if (shape[d] > 1 && (uint64_t)v->strides[d] != n * width) dense = false;
      n *= (size_t)shape[d];
    }
    /* Matching full chunks can stay in physical block order during a cast. */
    bool packed = aligned && n * width == (size_t)array->sc->chunksize &&
                  n * dest == (size_t)out->sc->chunksize;
    if (packed) {
      int bytes = blosc2_schunk_decompress_chunk(array->sc, (int64_t)chunk, buffer, (int32_t)(n * width));
      if (bytes != (int)(n * width)) {
        rc = bytes < 0 ? bytes : BLOSC2_ERROR_DATA;
        break;
      }
      direct++;
    }
    /* Each span has constant stride along the innermost axis. */
    size_t row = flat_chunks ? n : out->ndim ? (size_t)shape[out->ndim - 1] : 1;
    uint64_t step = out->ndim ? (uint64_t)v->strides[out->ndim - 1] : width;
    for (size_t i = 0; !dense && !packed && i < n && rc >= 0; i += row) {
      uint64_t off = flat_chunks ? v->offset + first * step : base;
      size_t pos = i / row;
      for (int d = out->ndim - 1; d-- > 0;) {
        off += (pos % (size_t)shape[d]) * (uint64_t)v->strides[d];
        pos /= (size_t)shape[d];
      }
      if (!read && (!out->ndim || v->strides[out->ndim-1] >= 0)) {
        if (reader)
          rc = b2nd_field_reader_read_span(reader, (size_t)(off / record), (size_t)(step / record),
                                           row, buffer + i*width, row*width);
        else
          b2nd_copy_strided(buffer + i*width, width, (const uint8_t *)v->base + (size_t)off, (size_t)step, row, width);
        continue;
      }
      for (size_t j = 0; rc >= 0 && j < row;) {
        size_t offsets[512], count = row-j > 512 ? 512 : row-j;
        uint8_t *dst = buffer + (i+j)*width;
        for (size_t k = 0; k < count; k++, off += step) {
          if (reader || read) offsets[k] = (size_t)(off / record);
          else memcpy(dst + k*width, (const uint8_t *)v->base + (size_t)off, width);
        }
        if (reader) rc = b2nd_field_reader_read(reader, offsets, count, dst, count*width);
        if (read && read((void *)v->base, offsets, count, dst, count*width)) rc = BLOSC2_ERROR_FAILURE;
        j += count;
      }
    }
    if (rc < 0) break;
    if (cast) {
      me_fp_scope scope;
      me_fp_status fp;
      if (me_fp_scope_begin(&scope, &fp, NULL) != ME_SUCCESS) { rc = BLOSC2_ERROR_FAILURE; break; }
      unsigned flags = 0;
      const uint8_t *input = dense ? (const uint8_t *)v->base + base : NULL;
      if (!input || !b2nd_cast_numeric(input, buffer, n, from, (int)width, to, (int)dest)) {
        if (input) memcpy(buffer, input, n * width);
        flags = b2nd_convert_panel(buffer, n, from, (int)width, bound.swap, to, (int)dest, false);
      }
      if (me_fp_scope_end(&scope, NULL) != ME_SUCCESS) { rc = BLOSC2_ERROR_FAILURE; break; }
      if (cast_flags) *cast_flags |= flags | fp.flags;
      if (!native) b2nd_convert_panel(buffer, n, to, (int)dest, true, to, (int)dest, false);
    }
    if (packed) {
      int64_t result = blosc2_schunk_update_buffer(out->sc, (int64_t)chunk, buffer, (int32_t)(n*dest));
      if (result < 0) rc = (int)result;
    } else {
      rc = b2nd_set_slice_cbuffer(buffer, shape, (int64_t)(n*dest), start, stop, out);
    }
  }
  free(buffer);
  if (decodes && reader) *decodes = direct + b2nd_field_reader_decodes(reader);
  b2nd_field_reader_free(reader);
  return rc;
}

static int api_stream_scan_axis(const b2nd_array_t *array, const b2nd_plan_info_t *plan) {
  if (array->ndim == 1 || (plan->reducer != B2ND_REDUCTION_CUMULATIVE_SUM &&
                          plan->reducer != B2ND_REDUCTION_CUMULATIVE_PROD)) return -1;
  int axis = plan->axes[0];
  return axis < 0 ? axis + array->ndim : axis;
}

static size_t api_stream_output_bytes(const b2nd_array_t *array, const b2nd_plan_info_t *plan,
                                      size_t *prefix_items) {
  size_t width = plan->itemsize;
  int axis = api_stream_scan_axis(array, plan);
  if (array->extchunknitems <= 0 ||
      (uint64_t)array->extchunknitems > (SIZE_MAX - BLOSC2_MAX_OVERHEAD) / 2 / width ||
      (uint64_t)array->extchunknitems > BLOSC2_MAX_BUFFERSIZE / width) return 0;
  size_t physical = 1, chunks = 1, block_items = 1, prefixes = axis >= 0 ? 1 : 0;
  for (int d = 0; d < array->ndim; d++) {
    if (array->shape[d] <= 0 || (uint64_t)array->shape[d] > SIZE_MAX ||
        array->chunkshape[d] <= 0 || array->blockshape[d] <= 0) return 0;
    size_t s = (size_t)array->shape[d], c = (size_t)array->chunkshape[d], b = (size_t)array->blockshape[d];
    size_t grid = 1 + (s - 1) / c, blocks = 1 + (c - 1) / b;
    if (blocks > SIZE_MAX / b || blocks * b > (size_t)array->extchunknitems / physical ||
        grid > SIZE_MAX / chunks || b > (size_t)array->extchunknitems / block_items) return 0;
    physical *= blocks * b;
    chunks *= grid;
    block_items *= b;
    if (axis >= 0 && d != axis) prefixes *= c < s ? c : s;
  }
  if ((uint64_t)array->sc->nchunks != chunks || (uint64_t)array->extchunknitems != physical ||
      (uint64_t)array->blocknitems != block_items || (size_t)array->sc->chunksize != physical * width) return 0;
  size_t chunk_workspace = 2 * physical * width + BLOSC2_MAX_OVERHEAD;
  if (width > sizeof(uint64_t)) {
    if (prefixes > SIZE_MAX / 2) return 0;
    prefixes *= 2;
  }
  if (prefixes > (SIZE_MAX - chunk_workspace) / sizeof(uint64_t)) return 0;
  if (prefix_items) *prefix_items = prefixes;
  return chunk_workspace + prefixes * sizeof(uint64_t);
}

int b2nd_argsort_records(const b2nd_view_t *v, const size_t *offsets, const b2nd_exec_dtype_t *types,
                         size_t nkeys, int64_t *positions, size_t capacity, size_t budget) {
  if (!v || !v->ndim || !nkeys || !offsets || !types || nkeys > SIZE_MAX / sizeof(*offsets) ||
      nkeys > SIZE_MAX / sizeof(*types)) return BLOSC2_ERROR_INVALID_PARAM;
  bound_view bound = {.view = *v};
  bound.view.dtype = B2ND_DTYPE_BYTES;
  if (!bound_layout(&bound, NULL) || (bound.items && !positions) || bound.items > capacity / 8 ||
      b2nd_memory_overlap(positions, bound.items * 8, v->base, v->capacity) ||
      b2nd_memory_overlap(positions, bound.items * 8, v, sizeof(*v)) ||
      b2nd_memory_overlap(positions, bound.items * 8, offsets, nkeys * sizeof(*offsets)) ||
      b2nd_memory_overlap(positions, bound.items * 8, types, nkeys * sizeof(*types)))
    return BLOSC2_ERROR_INVALID_PARAM;
  size_t widest = 0;
  for (size_t k = 0; k < nkeys; k++) {
    size_t width = sort_width(types[k]);
    if (!width || offsets[k] > v->itemsize || width > v->itemsize - offsets[k])
      return BLOSC2_ERROR_INVALID_PARAM;
    if (width > widest) widest = width;
  }
  if (!bound.items) return 0;
  size_t last = v->ndim-1, cols = (size_t)v->shape[last];
  int64_t stride = v->strides[last];
  size_t step = (size_t)(stride < 0 ? 0 - (uint64_t)stride : (uint64_t)stride);
  bool direct = nkeys == 1 && stride >= 0 && step == widest;
  size_t per = 16 + (direct ? 0 : widest);
  if (cols > budget / per) return BLOSC2_ERROR_INVALID_PARAM;
  int64_t *scratch = malloc(cols * per);
  if (!scratch) return BLOSC2_ERROR_MEMORY_ALLOC;
  row_sort_job job = {.offsets=offsets, .types=types, .nkeys=nkeys, .width=step, .cols=cols, .stop=1,
                      .scratch=scratch, .field=direct ? NULL : (uint8_t *)(scratch + 2*cols),
                      .reversed=stride < 0};
  for (size_t row = 0; row < bound.items/cols; row++) {
    uint64_t offset = v->offset;
    size_t pos = row;
    for (size_t d = last; d-- > 0;) {
      offset += pos % (size_t)v->shape[d] * (uint64_t)v->strides[d];
      pos /= (size_t)v->shape[d];
    }
    job.values = (const uint8_t *)v->base + (size_t)offset;
    job.positions = positions + row*cols;
    sort_rows(&job);
    if (job.rc) break;
  }
  free(scratch);
  return job.rc;
}

static void reverse_positions(int64_t *order, size_t n) {
  for (size_t i = 0; i < n/2; ++i) {
    int64_t tmp = order[i];
    order[i] = order[n-1-i];
    order[n-1-i] = tmp;
  }
}

int b2nd_argsort_views(const b2nd_view_t *keys, const uint8_t *descending, size_t nkeys,
                       int64_t *positions, size_t capacity, size_t budget) {
  if (!keys || !nkeys || keys[0].shape[0] < 0 || (uint64_t)keys[0].shape[0] > budget / 16 ||
      nkeys > SIZE_MAX / sizeof(*keys)) return BLOSC2_ERROR_INVALID_PARAM;
  size_t n = (size_t)keys[0].shape[0];
  if ((n && !positions) || capacity < n * 8 ||
      b2nd_memory_overlap(positions, n * 8, keys, nkeys * sizeof(*keys)) ||
      (descending && b2nd_memory_overlap(positions, n * 8, descending, nkeys))) return BLOSC2_ERROR_INVALID_PARAM;
  for (size_t i = 0; i < nkeys; ++i) {
    const b2nd_view_t *v = keys + i;
    bound_view bound = {.view = *v};
    bound.view.dtype = B2ND_DTYPE_BYTES;
    if (v->ndim != 1 || v->shape[0] != keys[0].shape[0] || v->byte_order ||
        (n > 1 && (v->strides[0] < 0 || (uint64_t)v->strides[0] != v->itemsize)) ||
        !bound_layout(&bound, NULL) || b2nd_memory_overlap(positions, n * 8, v->base, v->capacity) ||
        (v->dtype == B2ND_DTYPE_STRING ? v->itemsize % 4 != 0 :
         v->dtype != B2ND_DTYPE_BYTES && sort_width(v->dtype) != v->itemsize))
      return BLOSC2_ERROR_INVALID_PARAM;
  }
  if (!n) return 0;
  int64_t *scratch = malloc(n * 16);
  if (!scratch) return BLOSC2_ERROR_MEMORY_ALLOC;
  uint64_t *codes = (uint64_t *)(scratch + n);
  for (size_t i = 0; i < n; ++i) positions[i] = (int64_t)i;
  int rc = 0;
  for (size_t k = nkeys; k-- > 0;) {
    const b2nd_view_t *v = keys + k;
    const void *values = (const uint8_t *)v->base + v->offset;
    bool desc = descending && descending[k];
    b2nd_exec_dtype_t type = v->dtype;
    /* Reversing both before and after a stable pass preserves tie order. */
    if (desc) reverse_positions(positions, n);
    if (desc && type == B2ND_SORT_FLOAT16) type = B2ND_SORT_FLOAT16_NAN_FIRST;
    bool ok;
    if (type == B2ND_DTYPE_STRING || type == B2ND_DTYPE_BYTES) {
#if ME_ARGSORT_REFINE_API >= 2
      ok = me_argsort_refine_text(values, n, v->itemsize, type == B2ND_DTYPE_STRING ? 4 : 1, positions, scratch);
#else
      rc = BLOSC2_ERROR_NOT_FOUND;
      break;
#endif
    } else {
      ok = refine_key(type, values, n, positions, scratch, codes);
    }
    if (desc) {
      reverse_positions(positions, n);
      if (type == B2ND_SORT_LONGDOUBLE)
        ok = ok && refine_key(B2ND_SORT_ISNAN_LONGDOUBLE, values, n, positions, scratch, codes);
      else if (type == B2ND_DTYPE_FLOAT32 || type == B2ND_DTYPE_FLOAT64)
        ok = ok && refine_key(type == B2ND_DTYPE_FLOAT32 ? B2ND_SORT_ISNAN32 : B2ND_SORT_ISNAN64,
                              values, n, positions, scratch, codes);
    }
    if (!ok) { rc = BLOSC2_ERROR_INVALID_PARAM; break; }
  }
  free(scratch);
  return rc;
}

int b2nd_cast_view(const b2nd_view_t *v, b2nd_exec_dtype_t type, size_t dest,
                   void *dst, size_t capacity, unsigned *cast_flags) {
  if (cast_flags) *cast_flags = 0;
  char from, to;
  if (!v || !dest || !b2nd_storage_width(v->dtype, &from) ||
      (dest != b2nd_storage_width(type, &to) && !(dest == 2 && type == B2ND_DTYPE_FLOAT32)))
    return BLOSC2_ERROR_INVALID_PARAM;
  bound_view bound = {.view = *v};
  if (!bound_layout(&bound, NULL) || bound.items > capacity / dest ||
      (bound.items && !dst) || b2nd_memory_overlap(dst, capacity, v->base, v->capacity))
    return BLOSC2_ERROR_INVALID_PARAM;
  size_t width = bound.half ? 4 : v->itemsize;
  bool contiguous = !bound.swap && !bound.half;
  for (size_t d = v->ndim, stride = width; d-- > 0; stride *= (size_t)v->shape[d])
    if (v->shape[d] > 1 && (uint64_t)v->strides[d] != stride) contiguous = false;
  unsigned flags = 0;
  me_fp_scope scope;
  me_fp_status fp;
  if (me_fp_scope_begin(&scope, &fp, NULL) != ME_SUCCESS) return BLOSC2_ERROR_FAILURE;
  int rc = 0;
  bool converted = bound.items && contiguous && b2nd_cast_numeric((const uint8_t *)v->base + v->offset,
      dst, bound.items, from, (int)width, to, (int)dest);
  for (size_t i = 0; !converted && i < bound.items;) {
    uint8_t panel[256 * 2 * sizeof(long double)];
    size_t n = bound.items - i > 256 ? 256 : bound.items - i;
    if (contiguous) {
      memcpy(panel, (const uint8_t *)v->base + v->offset + i * width, n * width);
    } else {
      size_t indices[256];
      for (size_t j = 0; j < n; j++) indices[j] = i + j;
      if (read_bound_view(&bound, indices, n, panel, sizeof(panel), NULL)) {
        rc = BLOSC2_ERROR_FAILURE;
        break;
      }
    }
    flags |= b2nd_convert_panel(panel, n, from, (int)width, false,
                                to, (int)dest, false);
    memcpy((uint8_t *)dst + i * dest, panel, n * dest);
    i += n;
  }
  if (me_fp_scope_end(&scope, NULL) != ME_SUCCESS) return BLOSC2_ERROR_FAILURE;
  if (cast_flags) *cast_flags = flags | fp.flags;
  return rc;
}

static bool api_sink_view_overlap(const b2nd_array_t *array, const void *base, size_t bytes) {
  if (!bytes) return false;
  if (array->sc->frame) {
    const blosc2_frame_s *frame = (const blosc2_frame_s *)array->sc->frame;
    return frame->cframe && frame->len > 0 &&
        ((uint64_t)frame->len > SIZE_MAX ||
         b2nd_memory_overlap(base, bytes, frame->cframe, (size_t)frame->len));
  }
  if (!array->sc->data && array->sc->nchunks) return true;
  for (int64_t i = 0; i < array->sc->nchunks; i++) {
    int32_t nbytes, cbytes, blocksize;
    const void *chunk = array->sc->data[i];
    if (!chunk || blosc2_cbuffer_sizes(chunk, &nbytes, &cbytes, &blocksize) < 0 || cbytes <= 0 ||
        b2nd_memory_overlap(base, bytes, chunk, (size_t)cbytes)) return true;
  }
  return false;
}

static bool partition_destination(b2nd_array_t *out, const b2nd_plan_info_t *plan,
                                  const b2nd_schedule_info_t *s, const b2nd_array_t *const *arrays,
                                  const b2nd_exec_view *views, size_t ninputs) {
  b2nd_exec_input_meta_t meta;
  b2nd_exec_error_t error = B2ND_EXEC_ERROR_INITIALIZER;
  if (api_array_meta(out, &meta, &error) != B2ND_EXEC_SUCCESS ||
      meta.dtype != plan->dtype || meta.itemsize != plan->itemsize || !out->sc->cctx ||
      (uint64_t)out->nitems != s->output_items) return false;
  /* Indexing can drop or insert singleton axes without changing row order. */
  size_t d = 0;
  for (size_t j = 0; j < meta.ndim; ++j) {
    if (meta.shape[j] == 1) continue;
    while (d < s->output_ndim && s->output_shape[d] == 1) ++d;
    if (d == s->output_ndim || s->output_shape[d++] != meta.shape[j]) return false;
  }
  while (d < s->output_ndim) if (s->output_shape[d++] != 1) return false;
  for (size_t i = 0; i < ninputs; ++i) {
    if ((arrays[i] && (!arrays[i]->sc || b2nd_array_may_alias(arrays[i], out))) ||
        api_sink_view_overlap(out, views[i].base, views[i].capacity)) return false;
  }
  return true;
}

static bool api_view_matches_meta(const b2nd_view_t *v, const b2nd_exec_input_meta *expected) {
  if (v->offset > v->capacity) return false;
  if (v->dtype != B2ND_DTYPE_AUTO) {
    me_dtype dt = ME_AUTO;
    if (!api_to_me_dtype(v->dtype, &dt) || dt != expected->dtype) {
      return false;
    }
    if (v->itemsize && v->itemsize != expected->itemsize) {
      return false;
    }
    if (v->ndim != expected->ndim) {
      return false;
    }
    for (size_t d = 0; d < expected->ndim; d++) {
      if (v->shape[d] != expected->shape[d]) {
        return false;
      }
    }
  } else if (v->itemsize && v->itemsize != expected->itemsize) {
    return false;
  }
  return true;
}

static void api_fill_native_view(const b2nd_view_t *src, b2nd_exec_view *dst) {
  *dst = (b2nd_exec_view){0};
  dst->struct_size = sizeof(*dst);
  dst->base = src->base;
  dst->capacity = src->capacity;
  dst->offset = (size_t)src->offset;
  memcpy(dst->strides, src->strides, sizeof(dst->strides));
  dst->byte_order = (unsigned)src->byte_order;
}

static void api_fill_native_output_view(const b2nd_output_view_t *src, b2nd_exec_output_view *dst) {
  *dst = (b2nd_exec_output_view){0};
  dst->struct_size = sizeof(*dst);
  dst->base = src->base;
  dst->capacity = src->capacity;
  dst->offset = src->offset;
  memcpy(dst->strides, src->strides, sizeof(dst->strides));
}

static bool api_view_contiguous_mut_buffer(const b2nd_output_view_t *v,
                                           size_t out_ndim, const int64_t *out_shape,
                                           size_t out_items, size_t itemsize,
                                           me_mut_buffer *out) {
  if (out_items == 0) {
    *out = (me_mut_buffer){v->base, v->capacity};
    return true;
  }
  if (!v->base || v->offset > v->capacity || out_items > SIZE_MAX / itemsize ||
      (uintptr_t)v->base > UINTPTR_MAX - v->offset) {
    return false;
  }
  size_t need = out_items * itemsize;
  if (v->capacity - v->offset < need) {
    return false;
  }
  int64_t expected = (int64_t)itemsize;
  for (size_t d = out_ndim; d-- > 0;) {
    if (v->strides[d] != expected) {
      return false;
    }
    if (out_shape[d] > INT64_MAX / expected) {
      return false;
    }
    expected *= out_shape[d];
  }
  *out = (me_mut_buffer){(unsigned char *)v->base + v->offset, v->capacity - v->offset};
  return true;
}

static b2nd_exec_status_t api_read_schedule_input(const b2nd_schedule_t *schedule, size_t slot,
                                                  b2nd_exec_input_meta *out) {
  if (!schedule || !out || slot >= schedule->ninputs) {
    return B2ND_EXEC_ERR_INVALID_ARG;
  }
  *out = schedule->inputs[slot];
  return B2ND_EXEC_SUCCESS;
}

b2nd_exec_status_t b2nd_schedule_admit(const b2nd_schedule_t *schedule,
                                       const b2nd_operand_t *inputs, size_t ninputs,
                                       const b2nd_output_t *output, bool *admitted,
                                       b2nd_exec_error_t *error) {
  if (admitted) {
    *admitted = false;
  }
  api_clear_error(error);
  if (!schedule || !admitted || (ninputs && !inputs) || ninputs > B2ND_EXEC_MAX_INPUTS) {
    return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                         "Invalid admission arguments");
  }
  b2nd_plan_info_t pinfo = B2ND_PLAN_INFO_INITIALIZER;
  b2nd_schedule_info_t sinfo = B2ND_SCHEDULE_INFO_INITIALIZER;
  if (b2nd_plan_describe(schedule->owner, &pinfo) != B2ND_EXEC_SUCCESS ||
      b2nd_schedule_describe(schedule, &sinfo) != B2ND_EXEC_SUCCESS) {
    return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                         "Invalid schedule metadata");
  }
  if (ninputs != pinfo.ninputs) {
    return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                         "Input count mismatch");
  }
  b2nd_operand_t ops[B2ND_EXEC_MAX_INPUTS];
  for (size_t i = 0; i < ninputs; i++) {
    ops[i] = (b2nd_operand_t)B2ND_OPERAND_INITIALIZER;
    if (!api_copy_in(&inputs[i], inputs[i].struct_size, B2ND_OPERAND_V1_SIZE,
                     &ops[i], sizeof(ops[i]))) {
      return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Invalid operand struct_size");
    }
    if (ops[i].kind < B2ND_OPERAND_ARRAY || ops[i].kind > B2ND_OPERAND_SOURCE) {
      return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Invalid operand kind");
    }
  }
  b2nd_output_t out_op = B2ND_OUTPUT_INITIALIZER;
  if (output) {
    if (!api_copy_in(output, output->struct_size, B2ND_OUTPUT_V1_SIZE,
                     &out_op, sizeof(out_op))) {
      return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Invalid output struct_size");
    }
    if (out_op.kind < B2ND_OUTPUT_ARRAY || out_op.kind > B2ND_OUTPUT_SINK) {
      return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Invalid output kind");
    }
  }

  if (schedule->is_partition) {
    const b2nd_array_t *arrays[B2ND_EXEC_MAX_INPUTS] = {NULL};
    b2nd_exec_view views[B2ND_EXEC_MAX_INPUTS] = {{0}};
    b2nd_exec_source sources[B2ND_EXEC_MAX_INPUTS] = {{0}};
    api_cb_ctx cb_ctxs[B2ND_EXEC_MAX_INPUTS] = {{0}};
    for (size_t i = 0; i < ninputs; i++) {
      b2nd_exec_input_meta meta = {0};
      b2nd_exec_schedule_input(schedule->single, i, &meta);
      if (ops[i].kind == B2ND_OPERAND_ARRAY) {
        if (!ops[i].as.array) {
          return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                               "NULL array operand");
        }
        arrays[i] = ops[i].as.array;
      } else if (ops[i].kind == B2ND_OPERAND_VIEW) {
        if (!api_view_matches_meta(&ops[i].as.view, &meta)) {
          return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                               "Operand view metadata mismatch");
        }
        api_fill_native_view(&ops[i].as.view, &views[i]);
      } else {
        if (!ops[i].as.source.read) {
          return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                               "Source operand requires read callback");
        }
        cb_ctxs[i].user_context = ops[i].as.source.context;
        cb_ctxs[i].read = ops[i].as.source.read;
        sources[i].struct_size = sizeof(sources[i]);
        if (!api_to_me_dtype(ops[i].as.source.dtype, &sources[i].dtype)) {
          return api_set_error(error, B2ND_EXEC_ERR_SIGNATURE, 0, 0, UINT32_MAX, SIZE_MAX,
                               "Invalid source dtype");
        }
        sources[i].itemsize = ops[i].as.source.itemsize;
        sources[i].ndim = ops[i].as.source.ndim;
        if (sources[i].ndim <= B2ND_EXEC_MAX_RANK) {
          memcpy(sources[i].shape, ops[i].as.source.shape,
                 sources[i].ndim * sizeof(int64_t));
        }
        sources[i].context = &cb_ctxs[i];
        sources[i].read = api_source_trampoline;
      }
    }
    bool native_adm = false;
    me_error me_err = {0};
    me_status mst = b2nd_exec_admit_partitions(
        schedule->single, ninputs ? arrays : NULL, ninputs ? views : NULL,
        ninputs ? sources : NULL, ninputs, &native_adm, &me_err);
    if (mst != ME_SUCCESS) {
      return api_from_me_error(error, mst, &me_err, UINT32_MAX, SIZE_MAX);
    }
    if (native_adm && output && out_op.kind == B2ND_OUTPUT_ARRAY) {
      native_adm = partition_destination(out_op.as.array, &pinfo, &sinfo, arrays, views, ninputs);
    } else if (native_adm && output) {
      me_mut_buffer unused = {0};
      if (out_op.kind != B2ND_OUTPUT_VIEW || out_op.as.view.allow_alias ||
          !api_view_contiguous_mut_buffer(&out_op.as.view, sinfo.output_ndim,
                                          sinfo.output_shape, sinfo.output_items,
                                          pinfo.itemsize, &unused)) {
        native_adm = false;
      }
    }
    *admitted = native_adm;
    return B2ND_EXEC_SUCCESS;
  }

  bool has_array = false, has_view = false, has_source = false;
  for (size_t i = 0; i < ninputs; i++) {
    b2nd_exec_input_meta meta = {0};
    if (api_read_schedule_input(schedule, i, &meta) != B2ND_EXEC_SUCCESS) {
      return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Cannot read schedule input metadata");
    }
    if (ops[i].kind == B2ND_OPERAND_ARRAY) {
      has_array = true;
      b2nd_exec_status_t rej = B2ND_EXEC_SUCCESS;
      if (!api_admit_array_metadata(ops[i].as.array, &meta, &rej)) {
        if (rej == B2ND_EXEC_ERR_INVALID_ARG) {
          return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                               "Invalid array operand metadata");
        }
        return B2ND_EXEC_SUCCESS;
      }
    } else if (ops[i].kind == B2ND_OPERAND_VIEW) {
      has_view = true;
      if (!api_view_matches_meta(&ops[i].as.view, &meta)) {
        return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                             "Operand view metadata mismatch");
      }
      if (!schedule->is_staged) {
        b2nd_exec_view v;
        api_fill_native_view(&ops[i].as.view, &v);
        if (b2nd_exec_validate_view(schedule->single, i, &v, NULL) != ME_SUCCESS) {
          return B2ND_EXEC_SUCCESS;
        }
      }
    } else {
      has_source = true;
      if (!ops[i].as.source.read) {
        return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                             "Source operand requires read callback");
      }
      if (pinfo.has_where) {
        return B2ND_EXEC_SUCCESS;
      }
      if (me_to_api_dtype(meta.dtype) != ops[i].as.source.dtype ||
          meta.itemsize != ops[i].as.source.itemsize ||
          meta.ndim != ops[i].as.source.ndim) {
        return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                             "Source operand metadata mismatch");
      }
      for (size_t d = 0; d < meta.ndim; d++) {
        if (meta.shape[d] != ops[i].as.source.shape[d]) {
          return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                               "Source operand shape mismatch");
        }
      }
    }
  }
  if ((has_array && has_source) ||
      (schedule->is_staged && (has_array || has_source) && b2nd_exec_staged_has_mask(schedule->staged))) {
    return B2ND_EXEC_SUCCESS;
  }
  if (output) {
    if (out_op.kind == B2ND_OUTPUT_ARRAY) {
      if (schedule->is_staged || !pinfo.ninputs ||
          !api_admit_sink_array_metadata(out_op.as.array, &pinfo, &sinfo)) {
        return B2ND_EXEC_SUCCESS;
      }
      b2nd_run_options_t defaults = B2ND_RUN_OPTIONS_INITIALIZER;
      bool streaming = pinfo.reduction && sinfo.output_items > defaults.max_output_bytes / pinfo.itemsize;
      if (streaming) {
        size_t workspace = api_stream_output_bytes(out_op.as.array, &pinfo, NULL);
        if (!workspace || workspace > defaults.max_output_bytes) return B2ND_EXEC_SUCCESS;
      }
      for (size_t i = 0; i < ninputs; i++) {
        if (ops[i].kind == B2ND_OPERAND_ARRAY &&
            b2nd_array_may_alias(ops[i].as.array, out_op.as.array)) {
          return B2ND_EXEC_SUCCESS;
        }
        if (streaming && ops[i].kind == B2ND_OPERAND_VIEW &&
            api_sink_view_overlap(out_op.as.array, ops[i].as.view.base, ops[i].as.view.capacity)) {
          return B2ND_EXEC_SUCCESS;
        }
      }
    } else if (out_op.kind == B2ND_OUTPUT_SINK) {
      if (schedule->is_staged || has_array || !out_op.as.sink.write ||
          out_op.as.sink.dtype != pinfo.dtype || out_op.as.sink.itemsize != pinfo.itemsize ||
          out_op.as.sink.ndim != sinfo.output_ndim) {
        return B2ND_EXEC_SUCCESS;
      }
      for (size_t d = 0; d < sinfo.output_ndim; d++) {
        if (out_op.as.sink.shape[d] != sinfo.output_shape[d]) {
          return B2ND_EXEC_SUCCESS;
        }
      }
    } else {
      if (out_op.as.view.allow_alias && (schedule->is_staged || has_array || has_source)) {
        return B2ND_EXEC_SUCCESS;
      }
      if (!schedule->is_staged) {
        b2nd_exec_output_view view;
        api_fill_native_output_view(&out_op.as.view, &view);
        if (b2nd_exec_validate_output_view(schedule->single, &view, NULL) != ME_SUCCESS) {
          return B2ND_EXEC_SUCCESS;
        }
      }
    }
  }
  (void)has_view;
  *admitted = true;
  return B2ND_EXEC_SUCCESS;
}

static void api_fill_report_exec(b2nd_exec_report_t *dst, const b2nd_exec_report *src) {
  dst->tiles = src->tiles;
  dst->map_calls = src->map_calls;
  dst->direct_tiles = src->direct_tiles;
  dst->mapped_bytes = src->mapped_bytes;
  dst->fp.flags = src->fp.flags;
  dst->fp.supported = src->fp.supported;
  dst->fp_observed = src->fp_observed;
  dst->complex_map_ops = src->complex_map_ops;
  dst->complex_map_flags = src->complex_map_flags;
  dst->mean_divide_flags = src->mean_divide_flags;
  dst->empty_statistic = src->empty_statistic;
  dst->invalid_dof = src->invalid_dof;
  dst->cast_flags = src->cast_flags;
  dst->scan_arithmetic_flags = src->scan_arithmetic_flags;
  dst->cast_invalid = src->cast_invalid;
  dst->scan_arithmetic_invalid = src->scan_arithmetic_invalid;
  dst->tasks = src->tasks;
  dst->worker_bytes = src->worker_bytes;
  dst->gather_bytes = src->gather_bytes;
  dst->gathered_bytes = src->gathered_bytes;
  dst->staging_bytes = src->staging_bytes;
  dst->interpreter_calls = src->interpreter_calls;
  dst->jit_calls = src->jit_calls;
}

static void api_fill_report_storage(b2nd_exec_report_t *dst,
                                    const b2nd_exec_storage_report *src) {
  api_fill_report_exec(dst, &src->execution);
  dst->decode_bytes = src->decode_bytes;
  dst->storage_metadata_bytes = src->storage_metadata_bytes;
  dst->decodes = src->decodes;
  dst->decoded_bytes = src->decoded_bytes;
  dst->cache_hits = src->cache_hits;
  dst->read_spans = src->read_spans;
  dst->evaluated_groups = src->evaluated_groups;
  dst->max_group_items = src->max_group_items;
}

static void api_fill_report_cb(b2nd_exec_report_t *dst,
                               const b2nd_exec_callback_report *src) {
  api_fill_report_exec(dst, &src->execution);
  dst->read_calls = src->read_calls;
  dst->read_items = src->read_items;
  dst->max_read_items = src->max_read_items;
  dst->read_bytes = src->read_bytes;
  dst->write_calls = src->write_calls;
  dst->write_items = src->write_items;
  dst->max_write_items = src->max_write_items;
  dst->written_bytes = src->written_bytes;
  dst->index_buffer_bytes = src->index_buffer_bytes;
  dst->output_buffer_bytes = src->output_buffer_bytes;
}

typedef struct {
  b2nd_array_t *array;
  unsigned char *buffer, *compressed;
  blosc2_context *compressor;
  size_t width, chunk_items, chunk_bytes, nitems, next, used;
  b2nd_exec_report_t *report;
  size_t chunk, chunk_index, origin[B2ND_EXEC_MAX_RANK], extent[B2ND_EXEC_MAX_RANK];
  size_t block, item, block_stride, item_stride;
  size_t scan_pos, scan_group;
  int scan_axis;
  uint64_t *prefixes;
} api_output_stream;

static me_status api_stream_error(me_error *error, me_status status, const char *message) {
  if (error) {
    *error = (me_error){0};
    error->status = status;
    snprintf(error->message, sizeof(error->message), "%s", message);
  }
  return status;
}

static me_status api_stream_flush(api_output_stream *stream, me_error *error) {
  int bytes = blosc2_compress_ctx(stream->compressor, stream->buffer, (int32_t)stream->chunk_bytes,
      stream->compressed, (int32_t)(stream->chunk_bytes + BLOSC2_MAX_OVERHEAD));
  if (bytes <= 0 || blosc2_schunk_update_chunk(stream->array->sc, (int64_t)stream->chunk_index,
                                               stream->compressed, true) < 0) {
    return api_stream_error(error, ME_ERR_EVAL, "Failed writing compressed output chunk");
  }
  stream->array->chunk_cache.nchunk = -1;
  memset(stream->buffer, 0, stream->chunk_bytes);
  stream->chunk++;
  stream->used = 0;
  stream->scan_group = 0;
  return ME_SUCCESS;
}

static void api_stream_begin_chunk(api_output_stream *stream) {
  const b2nd_array_t *a = stream->array;
  size_t chunk = stream->chunk, axis_coord = 0;
  if (stream->scan_axis >= 0) {
    // Visit all chunks along the scan axis before reusing their prefix states.
    int axis = stream->scan_axis;
    size_t grid = 1 + ((size_t)a->shape[axis] - 1) / (size_t)a->chunkshape[axis];
    axis_coord = chunk % grid;
    chunk /= grid;
  }
  size_t stride = 1;
  stream->chunk_items = 1;
  stream->chunk_index = 0;
  for (int d = a->ndim; d-- > 0;) {
    size_t shape = (size_t)a->shape[d], c = (size_t)a->chunkshape[d];
    size_t grid = 1 + (shape - 1) / c;
    size_t coord = axis_coord;
    if (d != stream->scan_axis) {
      coord = chunk % grid;
      chunk /= grid;
    }
    stream->chunk_index += coord * stride;
    stride *= grid;
    stream->origin[d] = coord * c;
    size_t rest = shape - stream->origin[d];
    stream->extent[d] = rest < c ? rest : c;
    stream->chunk_items *= stream->extent[d];
  }
}

static size_t api_stream_locate_group(api_output_stream *stream, size_t local) {
  const b2nd_array_t *a = stream->array;
  size_t group = 0, block = 0, item = 0;
  size_t group_stride = 1, block_stride = 1, item_stride = 1;
  for (int d = a->ndim; d-- > 0;) {
    size_t b = (size_t)a->blockshape[d], c = (size_t)a->chunkshape[d];
    if (d == stream->scan_axis) {
      stream->block_stride = block_stride;
      stream->item_stride = item_stride;
    } else {
      size_t coord = local % stream->extent[d];
      local /= stream->extent[d];
      group += (stream->origin[d] + coord) * group_stride;
      block += (coord / b) * block_stride;
      item += (coord % b) * item_stride;
      group_stride *= (size_t)a->shape[d];
    }
    block_stride *= 1 + (c - 1) / b;
    item_stride *= b;
  }
  stream->block = block;
  stream->item = item;
  return group;
}

static size_t api_stream_group(void *context) {
  api_output_stream *stream = context;
  if (!stream->used) api_stream_begin_chunk(stream);
  return api_stream_locate_group(stream, stream->used);
}

static size_t api_stream_scan_span(void *context, size_t *group, size_t *pos, uint64_t **state) {
  api_output_stream *stream = context;
  if (stream->next == stream->nitems) return 0;
  if (!stream->used) api_stream_begin_chunk(stream);
  *group = api_stream_locate_group(stream, stream->scan_group);
  *pos = stream->origin[stream->scan_axis] + stream->scan_pos;
  *state = &stream->prefixes[stream->scan_group * (stream->width > sizeof(uint64_t) ? 2 : 1)];
  return stream->extent[stream->scan_axis] - stream->scan_pos;
}

static me_status api_stream_write(void *context, size_t offset, size_t count,
                                   me_buffer values, me_error *error) {
  api_output_stream *stream = context;
  if (offset != stream->next || count > stream->nitems - stream->next ||
      count > values.capacity / stream->width || (count && !values.data)) {
    return api_stream_error(error, ME_ERR_INVALID_ARG, "Invalid ordered output span");
  }
  if (stream->scan_axis >= 0) {
    size_t end = stream->extent[stream->scan_axis];
    if (count > end - stream->scan_pos) {
      return api_stream_error(error, ME_ERR_INVALID_ARG, "Invalid scan span");
    }
    const unsigned char *source = values.data;
    size_t b = (size_t)stream->array->blockshape[stream->scan_axis];
    size_t block_items = (size_t)stream->array->blocknitems;
    for (size_t i = 0; i < count;) {
      size_t pos = stream->scan_pos + i;
      size_t block = stream->block + pos / b * stream->block_stride;
      size_t item = stream->item + pos % b * stream->item_stride;
      size_t run = b - pos % b;
      if (run > count - i) run = count - i;
      b2nd_copy_strided(stream->buffer + (block * block_items + item) * stream->width,
          stream->item_stride * stream->width, source + i * stream->width, stream->width, run, stream->width);
      i += run;
    }
    stream->scan_pos += count;
    if (stream->scan_pos == end) {
      stream->scan_pos = 0;
      stream->scan_group++;
    }
    stream->used += count;
    stream->next += count;
    if (stream->used == stream->chunk_items) {
      me_status status = api_stream_flush(stream, error);
      if (status != ME_SUCCESS) return status;
    }
  } else if (stream->array->ndim > 1) {
    if (count != 1) return api_stream_error(error, ME_ERR_INVALID_ARG, "Expected one output group");
    if (stream->nitems == 1) api_stream_group(stream);
    size_t slot = stream->block * (size_t)stream->array->blocknitems + stream->item;
    memcpy(stream->buffer + slot * stream->width, values.data, stream->width);
    stream->next++;
    if (++stream->used == stream->chunk_items) {
      me_status status = api_stream_flush(stream, error);
      if (status != ME_SUCCESS) return status;
    }
  } else {
    const unsigned char *source = values.data;
    size_t remaining = count;
    while (remaining) {
      size_t take = stream->chunk_items - stream->used;
      if (take > remaining) take = remaining;
      memcpy(stream->buffer + stream->used * stream->width, source, take * stream->width);
      stream->used += take;
      stream->next += take;
      source += take * stream->width;
      remaining -= take;
      if (stream->used == stream->chunk_items || stream->next == stream->nitems) {
        stream->chunk_index = stream->chunk;
        me_status status = api_stream_flush(stream, error);
        if (status != ME_SUCCESS) return status;
      }
    }
  }
  stream->report->write_calls++;
  stream->report->write_items += count;
  stream->report->written_bytes += count * stream->width;
  if (count > stream->report->max_write_items) stream->report->max_write_items = count;
  return ME_SUCCESS;
}

static me_status api_stream_reduction(const b2nd_schedule_t *schedule,
                                       const b2nd_array_t *const *arrays,
                                       const b2nd_exec_view *views, size_t ninputs,
                                       bool has_array, b2nd_array_t *output,
                                       const b2nd_plan_info_t *pinfo,
                                       const b2nd_schedule_info_t *sinfo,
                                       const b2nd_run_options_t *options,
                                       const b2nd_exec_jobs *jobs,
                                       b2nd_exec_report_t *report, me_error *error) {
  size_t prefix_items = 0;
  size_t workspace = api_stream_output_bytes(output, pinfo, &prefix_items);
  if (!workspace || workspace > options->max_output_bytes) {
    return api_stream_error(error, ME_ERR_INVALID_ARG, "Compressed output chunk budget exceeded");
  }
  for (size_t i = 0; i < ninputs; i++) {
    if ((arrays[i] && b2nd_array_may_alias(arrays[i], output)) ||
        api_sink_view_overlap(output, views[i].base, views[i].capacity)) {
      return api_stream_error(error, ME_ERR_UNSUPPORTED, "Aliased compressed streaming output");
    }
  }
  size_t chunk_items = (size_t)output->chunkshape[0];
  size_t chunk_bytes = (size_t)output->extchunknitems * pinfo->itemsize;
  unsigned char *buffer = calloc(1, chunk_bytes);
  unsigned char *compressed = malloc(chunk_bytes + BLOSC2_MAX_OVERHEAD);
  uint64_t *prefixes = prefix_items ? malloc(prefix_items * sizeof(*prefixes)) : NULL;
  blosc2_cparams cp;
  blosc2_context *compressor = NULL;
  if (blosc2_ctx_get_cparams(output->sc->cctx, &cp) == 0) {
    cp.nthreads = 1;
    cp.schunk = NULL;
    compressor = blosc2_create_cctx(cp);
  }
  if (!buffer || !compressed || !compressor || (prefix_items && !prefixes)) {
    free(buffer);
    free(compressed);
    free(prefixes);
    if (compressor) blosc2_free_ctx(compressor);
    return api_stream_error(error, ME_ERR_OOM, "Cannot allocate compressed output workspace");
  }
  api_output_stream stream = {.array = output, .buffer = buffer, .compressed = compressed,
      .compressor = compressor, .width = pinfo->itemsize, .chunk_items = chunk_items,
      .chunk_bytes = chunk_bytes, .nitems = sinfo->output_items, .report = report,
      .scan_axis = api_stream_scan_axis(output, pinfo), .prefixes = prefixes};
  b2nd_exec_writer writer = {&stream, api_stream_write,
      output->ndim > 1 && !prefix_items ? api_stream_group : NULL,
      prefix_items ? api_stream_scan_span : NULL};
  me_status status;
  if (has_array) {
    b2nd_exec_storage_report native = {0};
    status = b2nd_exec_sink_typed_writer(schedule->single, arrays, views, ninputs, &writer,
        options->raise_mask, options->max_decode_bytes, options->max_gather_bytes,
        jobs, &native, error);
    api_fill_report_storage(report, &native);
  } else {
    b2nd_exec_report native = {0};
    status = b2nd_exec_execute_writer(schedule->single, views, NULL, ninputs, &writer,
        options->raise_mask, options->max_gather_bytes, jobs, &native, error);
    api_fill_report_exec(report, &native);
  }
  report->output_buffer_bytes = workspace;
  if (status == ME_SUCCESS && (stream.next != stream.nitems || stream.used)) {
    status = api_stream_error(error, ME_ERR_EVAL, "Incomplete compressed output traversal");
  }
  blosc2_free_ctx(compressor);
  free(compressed);
  free(buffer);
  free(prefixes);
  return status;
}

static void api_fill_report_staged(b2nd_exec_report_t *dst,
                                   const b2nd_exec_staged_report *src,
                                   size_t nstages) {
  api_fill_report_storage(dst, &src->storage);
  dst->fp.flags = src->fp.flags;
  dst->fp.supported = src->fp.supported;
  dst->entered_stages = src->entered_stages;
  dst->intermediate_bytes = src->intermediate_bytes;
  dst->live_intermediate_bytes = src->live_intermediate_bytes;
  dst->failed_stage = src->failed_stage;
  dst->failed_node = src->failed_node;
  bool seen_fp = false;
  for (size_t s = 0; s < src->entered_stages && s < nstages; s++) {
    const b2nd_exec_callback_report *sr = &src->stages[s];
    if (sr->execution.tasks > dst->tasks) dst->tasks = sr->execution.tasks;
    if (sr->execution.worker_bytes > dst->worker_bytes) dst->worker_bytes = sr->execution.worker_bytes;
    dst->mean_divide_flags |= sr->execution.mean_divide_flags;
    dst->empty_statistic |= sr->execution.empty_statistic;
    dst->invalid_dof |= sr->execution.invalid_dof;
    dst->cast_flags |= sr->execution.cast_flags;
    dst->scan_arithmetic_flags |= sr->execution.scan_arithmetic_flags;
    dst->cast_invalid |= sr->execution.cast_invalid;
    dst->scan_arithmetic_invalid |= sr->execution.scan_arithmetic_invalid;
    dst->tiles += sr->execution.tiles;
    dst->map_calls += sr->execution.map_calls;
    dst->direct_tiles += sr->execution.direct_tiles;
    if (sr->execution.mapped_bytes > dst->mapped_bytes) {
      dst->mapped_bytes = sr->execution.mapped_bytes;
    }
    if (sr->execution.gather_bytes > dst->gather_bytes) {
      dst->gather_bytes = sr->execution.gather_bytes;
    }
    dst->gathered_bytes += sr->execution.gathered_bytes;
    dst->interpreter_calls += sr->execution.interpreter_calls;
    dst->jit_calls += sr->execution.jit_calls;
    dst->read_calls += sr->read_calls;
    dst->read_items += sr->read_items;
    if (sr->max_read_items > dst->max_read_items) {
      dst->max_read_items = sr->max_read_items;
    }
    dst->read_bytes += sr->read_bytes;
    dst->write_calls += sr->write_calls;
    dst->write_items += sr->write_items;
    if (sr->max_write_items > dst->max_write_items) {
      dst->max_write_items = sr->max_write_items;
    }
    dst->written_bytes += sr->written_bytes;
    if (sr->index_buffer_bytes > dst->index_buffer_bytes) {
      dst->index_buffer_bytes = sr->index_buffer_bytes;
    }
    if (sr->output_buffer_bytes > dst->output_buffer_bytes) {
      dst->output_buffer_bytes = sr->output_buffer_bytes;
    }
    if (sr->execution.fp_observed) {
      dst->fp_observed = true;
      seen_fp = true;
    }
    if (dst->stage_reports && s < dst->stage_reports_cap) {
      b2nd_stage_report_t item = B2ND_STAGE_REPORT_INITIALIZER;
      item.tiles = sr->execution.tiles;
      item.map_calls = sr->execution.map_calls;
      item.direct_tiles = sr->execution.direct_tiles;
      item.mapped_bytes = sr->execution.mapped_bytes;
      item.gather_bytes = sr->execution.gather_bytes;
      item.gathered_bytes = sr->execution.gathered_bytes;
      item.interpreter_calls = sr->execution.interpreter_calls;
      item.jit_calls = sr->execution.jit_calls;
      item.read_calls = sr->read_calls;
      item.read_items = sr->read_items;
      item.max_read_items = sr->max_read_items;
      item.read_bytes = sr->read_bytes;
      item.write_calls = sr->write_calls;
      item.write_items = sr->write_items;
      item.max_write_items = sr->max_write_items;
      item.written_bytes = sr->written_bytes;
      item.index_buffer_bytes = sr->index_buffer_bytes;
      item.output_buffer_bytes = sr->output_buffer_bytes;
      item.fp.flags = sr->execution.fp.flags;
      item.fp.supported = sr->execution.fp.supported;
      item.fp_observed = sr->execution.fp_observed;
      api_copy_out(&item, sizeof(item), B2ND_STAGE_REPORT_V1_SIZE,
                   &dst->stage_reports[s], dst->stage_reports[s].struct_size);
    }
  }
  (void)seen_fp;
}

b2nd_exec_status_t b2nd_execute(const b2nd_schedule_t *schedule,
                                const b2nd_operand_t *inputs, size_t ninputs,
                                const b2nd_output_t *output,
                                const b2nd_run_options_t *options,
                                b2nd_exec_report_t *report, b2nd_exec_error_t *error) {
  api_clear_error(error);
  b2nd_exec_report_t local_rep = B2ND_EXEC_REPORT_INITIALIZER;
  if (report) {
    if (report->struct_size < B2ND_EXEC_REPORT_V1_SIZE) {
      return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Invalid execution report struct_size");
    }
    b2nd_exec_report_t user_in = B2ND_EXEC_REPORT_INITIALIZER;
    api_copy_in(report, report->struct_size, B2ND_EXEC_REPORT_V1_SIZE,
                &user_in, sizeof(user_in));
    local_rep.stage_reports = user_in.stage_reports;
    local_rep.stage_reports_cap = user_in.stage_reports_cap;
    if (local_rep.stage_reports_cap && !local_rep.stage_reports) {
      return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Missing stage_reports buffer");
    }
    for (size_t s = 0; s < local_rep.stage_reports_cap; s++) {
      if (local_rep.stage_reports[s].struct_size < B2ND_STAGE_REPORT_V1_SIZE) {
        return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                             "Invalid stage_report struct_size");
      }
      b2nd_stage_report_t z = B2ND_STAGE_REPORT_INITIALIZER;
      api_copy_out(&z, sizeof(z), B2ND_STAGE_REPORT_V1_SIZE,
                   &local_rep.stage_reports[s], local_rep.stage_reports[s].struct_size);
    }
    api_copy_out(&local_rep, sizeof(local_rep), B2ND_EXEC_REPORT_V1_SIZE,
                 report, report->struct_size);
  }
  if (!schedule || !output || (ninputs && !inputs) || ninputs > B2ND_EXEC_MAX_INPUTS) {
    return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                         "Invalid execution bindings");
  }
  b2nd_run_options_t ropts = B2ND_RUN_OPTIONS_INITIALIZER;
  if (options) {
    if (!api_copy_in(options, options->struct_size, B2ND_RUN_OPTIONS_V1_SIZE,
                     &ropts, sizeof(ropts))) {
      return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Invalid run options struct_size");
    }
  }
  if (!ropts.workers ||
      (ropts.raise_mask & ~(B2ND_FP_INVALID | B2ND_FP_DIVIDE | B2ND_FP_OVERFLOW | B2ND_FP_UNDERFLOW))) {
    return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                         "Invalid worker count or raise mask");
  }
  b2nd_plan_info_t pinfo = B2ND_PLAN_INFO_INITIALIZER;
  b2nd_schedule_info_t sinfo = B2ND_SCHEDULE_INFO_INITIALIZER;
  if (b2nd_plan_describe(schedule->owner, &pinfo) != B2ND_EXEC_SUCCESS ||
      b2nd_schedule_describe(schedule, &sinfo) != B2ND_EXEC_SUCCESS) {
    return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                         "Invalid schedule metadata");
  }
  if (ninputs != pinfo.ninputs) {
    return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                         "Execution input count mismatch");
  }
  b2nd_output_t out_op = B2ND_OUTPUT_INITIALIZER;
  if (!api_copy_in(output, output->struct_size, B2ND_OUTPUT_V1_SIZE,
                   &out_op, sizeof(out_op)) ||
      out_op.kind < B2ND_OUTPUT_ARRAY || out_op.kind > B2ND_OUTPUT_SINK) {
    return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                         "Invalid output descriptor");
  }
  if ((options && options->struct_size > B2ND_RUN_OPTIONS_V1_SIZE && options->struct_size < sizeof(ropts)) ||
      (!ropts.candidate_blocks && (ropts.prune_chunks || ropts.candidate_count)) ||
      (ropts.candidate_blocks && (out_op.kind != B2ND_OUTPUT_ARRAY || sinfo.output_ndim != 1 ||
          !ninputs || pinfo.reduction || schedule->is_staged || schedule->is_partition))) {
    return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                         "Invalid candidate block mask for this output");
  }

  const b2nd_array_t *arrays[B2ND_EXEC_MAX_INPUTS] = {NULL};
  b2nd_exec_view views[B2ND_EXEC_MAX_INPUTS] = {{0}};
  b2nd_exec_source sources[B2ND_EXEC_MAX_INPUTS] = {{0}};
  api_cb_ctx src_ctxs[B2ND_EXEC_MAX_INPUTS] = {{0}};
  bool has_array = false, has_view = false, has_source = false;

  for (size_t i = 0; i < ninputs; i++) {
    b2nd_operand_t op = B2ND_OPERAND_INITIALIZER;
    if (!api_copy_in(&inputs[i], inputs[i].struct_size, B2ND_OPERAND_V1_SIZE,
                     &op, sizeof(op)) ||
        op.kind < B2ND_OPERAND_ARRAY || op.kind > B2ND_OPERAND_SOURCE) {
      return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Invalid operand descriptor");
    }
    b2nd_exec_input_meta meta = {0};
    if (api_read_schedule_input(schedule, i, &meta) != B2ND_EXEC_SUCCESS) {
      return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Cannot query input metadata");
    }
    sources[i].struct_size = sizeof(sources[i]);
    sources[i].dtype = meta.dtype;
    sources[i].itemsize = meta.itemsize;
    sources[i].ndim = meta.ndim;
    if (meta.ndim <= B2ND_EXEC_MAX_RANK) {
      memcpy(sources[i].shape, meta.shape, meta.ndim * sizeof(int64_t));
    }
    if (op.kind == B2ND_OPERAND_ARRAY) {
      if (!op.as.array) {
        return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                             "NULL array operand");
      }
      arrays[i] = op.as.array;
      has_array = true;
    } else if (op.kind == B2ND_OPERAND_VIEW) {
      if (!api_view_matches_meta(&op.as.view, &meta)) {
        return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                             "View operand dtype or shape mismatch");
      }
      api_fill_native_view(&op.as.view, &views[i]);
      has_view = true;
    } else {
      if (!op.as.source.read) {
        return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                             "Source operand requires read callback");
      }
      me_dtype sdt = ME_AUTO;
      if (!api_to_me_dtype(op.as.source.dtype, &sdt)) {
        return api_set_error(error, B2ND_EXEC_ERR_SIGNATURE, 0, 0, UINT32_MAX, SIZE_MAX,
                             "Invalid source dtype");
      }
      src_ctxs[i].user_context = op.as.source.context;
      src_ctxs[i].read = op.as.source.read;
      sources[i].dtype = sdt;
      sources[i].itemsize = op.as.source.itemsize;
      sources[i].ndim = op.as.source.ndim;
      if (op.as.source.ndim <= B2ND_EXEC_MAX_RANK) {
        memcpy(sources[i].shape, op.as.source.shape, op.as.source.ndim * sizeof(int64_t));
      }
      sources[i].context = &src_ctxs[i];
      sources[i].read = api_source_trampoline;
      has_source = true;
    }
  }

  if (schedule->automatic && out_op.kind == B2ND_OUTPUT_VIEW &&
      !has_array && !has_source && !schedule->is_staged && !schedule->is_partition) {
    uintptr_t dst = (uintptr_t)out_op.as.view.base;
    b2nd_exec_output_view native_output;
    api_fill_native_output_view(&out_op.as.view, &native_output);
    for (size_t i = 0; i < ninputs; i++) {
      uintptr_t src = (uintptr_t)views[i].base;
      bool overlaps = dst <= src ? src - dst < out_op.as.view.capacity : dst - src < views[i].capacity;
      if (overlaps && views[i].capacity && out_op.as.view.capacity &&
          !b2nd_exec_scan_input_alias_safe(schedule->single, i, &views[i], &native_output)) {
        out_op.as.view.allow_alias = true;
        out_op.as.view.staging_budget = ropts.max_output_bytes;
      }
    }
  }
  if (schedule->automatic) {
    if (has_source || schedule->is_partition) ropts.workers = 1;
    else if (!schedule->is_staged) {
      ropts.workers = b2nd_exec_schedule_workers(schedule->single, ropts.workers, 128 * 1024);
    }
  }

  b2nd_exec_jobs jobs = {sizeof(jobs), ropts.workers, SIZE_MAX, ropts.candidate_blocks,
                         ropts.candidate_count, ropts.prune_chunks};
  if (ropts.has_worker_scratch) {
    jobs.max_worker_scratch = ropts.max_worker_scratch;
  } else if (ropts.workers > 1) {
    jobs.max_worker_scratch = ropts.max_gather_bytes
        ? ropts.max_gather_bytes : ((size_t)64 * 1024 * 1024);
  }
  const b2nd_exec_jobs *jobs_ptr =
      (ropts.workers > 1 || ropts.has_worker_scratch || ropts.candidate_blocks) ? &jobs : NULL;

  me_error me_err = {0};
  me_status mst = ME_SUCCESS;
  uint32_t err_node = UINT32_MAX;
  size_t err_stage = SIZE_MAX;

  if (schedule->is_partition) {
    if (ropts.workers > 1 && out_op.kind != B2ND_OUTPUT_ARRAY) {
      return api_set_error(error, B2ND_EXEC_ERR_UNSUPPORTED, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Multi-worker partition execution is not supported via this API");
    }
    me_mut_buffer out_buf = {0};
    b2nd_array_t *target = NULL;
    if (out_op.kind == B2ND_OUTPUT_ARRAY) {
      target = out_op.as.array;
      if (ropts.raise_mask || !partition_destination(target, &pinfo, &sinfo, arrays, views, ninputs))
        return api_set_error(error, B2ND_EXEC_ERR_UNSUPPORTED, 0, 0, UINT32_MAX, SIZE_MAX,
                             "Invalid or aliased compressed partition output");
    } else if (out_op.kind != B2ND_OUTPUT_VIEW || out_op.as.view.allow_alias) {
      return api_set_error(error, B2ND_EXEC_ERR_UNSUPPORTED, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Partition execution requires non-aliased output");
    } else if (!api_view_contiguous_mut_buffer(&out_op.as.view, sinfo.output_ndim, sinfo.output_shape,
                                               sinfo.output_items, pinfo.itemsize, &out_buf)) {
      return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Partition output must be contiguous with matching extent");
    }
    b2nd_exec_storage_report srep = {0};
    if (target && !has_source && sinfo.output_items && pinfo.itemsize <= UINT8_MAX &&
        pinfo.cardinality == B2ND_CARDINALITY_ELEMENTWISE &&
        b2nd_exec_matches_partitions(schedule->single, target) &&
        api_admit_sink_array_metadata(target, &pinfo, &sinfo) &&
        (size_t)target->sc->chunksize <= ropts.max_output_bytes) {
      mst = b2nd_exec_sink_array(schedule->single, arrays, has_view ? views : NULL, NULL, ninputs,
                                 target, 0, ropts.max_decode_bytes, ropts.max_gather_bytes,
                                 jobs_ptr, &srep, &me_err);
    } else {
      mst = b2nd_exec_execute_partitions(
          schedule->single, has_array ? arrays : NULL, has_view ? views : NULL,
          has_source ? sources : NULL, ninputs, out_buf, target, ropts.max_output_bytes, ropts.raise_mask,
          ropts.max_decode_bytes, ropts.max_gather_bytes, &srep, &me_err);
    }
    api_fill_report_storage(&local_rep, &srep);
    local_rep.output_buffer_bytes = srep.output_buffer_bytes;
    local_rep.write_calls = srep.write_calls;
    local_rep.written_bytes = srep.written_bytes;
    local_rep.write_items = srep.written_bytes / pinfo.itemsize;
    local_rep.max_write_items = srep.output_buffer_bytes / pinfo.itemsize;
  } else if (schedule->is_staged) {
    if (out_op.kind != B2ND_OUTPUT_VIEW || out_op.as.view.allow_alias) {
      return api_set_error(error, B2ND_EXEC_ERR_UNSUPPORTED, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Staged execution requires a non-aliased view output");
    }
    b2nd_exec_output_view out_view;
    api_fill_native_output_view(&out_op.as.view, &out_view);
    b2nd_exec_staged_report srep = {0};
    mst = b2nd_exec_staged_execute_sources_into(
        schedule->staged, has_array ? arrays : NULL, ninputs ? sources : NULL,
        has_view ? views : NULL, ninputs, &out_view, ropts.raise_mask,
        ropts.max_decode_bytes, ropts.max_gather_bytes, jobs_ptr, schedule->automatic, &srep, &me_err);
    api_fill_report_staged(&local_rep, &srep, pinfo.nstages);
    err_stage = srep.failed_stage;
    err_node = srep.failed_node;
  } else if (out_op.kind == B2ND_OUTPUT_ARRAY && pinfo.reduction) {
    if (!api_admit_sink_array_metadata(out_op.as.array, &pinfo, &sinfo)) {
      return api_set_error(error, B2ND_EXEC_ERR_UNSUPPORTED, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Unsupported compressed reduction destination");
    }
    if (sinfo.output_items > SIZE_MAX / pinfo.itemsize ||
        sinfo.output_items > (uint64_t)INT64_MAX / pinfo.itemsize) {
      return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Compressed reduction output size overflow");
    }
    if (sinfo.output_items > ropts.max_output_bytes / pinfo.itemsize && !has_source) {
      mst = api_stream_reduction(schedule, arrays, views, ninputs, has_array, out_op.as.array,
          &pinfo, &sinfo, &ropts, jobs_ptr, &local_rep, &me_err);
      if (report) api_copy_out(&local_rep, sizeof(local_rep), B2ND_EXEC_REPORT_V1_SIZE, report, report->struct_size);
      return api_from_me_error(error, mst, &me_err, UINT32_MAX, SIZE_MAX);
    }
    if (sinfo.output_items * pinfo.itemsize > ropts.max_output_bytes) {
      return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Compressed reduction output budget exceeded");
    }
    size_t bytes = sinfo.output_items * pinfo.itemsize;
    void *temporary = bytes ? malloc(bytes) : NULL;
    if (bytes && !temporary) {
      return api_set_error(error, B2ND_EXEC_ERR_OOM, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Cannot allocate compressed reduction output");
    }
    b2nd_output_t resident = B2ND_OUTPUT_INITIALIZER;
    resident.kind = B2ND_OUTPUT_VIEW;
    resident.as.view = (b2nd_output_view_t){.base = temporary, .capacity = bytes};
    size_t stride = pinfo.itemsize;
    for (size_t d = sinfo.output_ndim; d-- > 0;) {
      resident.as.view.strides[d] = (int64_t)stride;
      stride *= (size_t)sinfo.output_shape[d];
    }
    b2nd_exec_status_t st = b2nd_execute(schedule, inputs, ninputs, &resident, &ropts, &local_rep, error);
    local_rep.output_buffer_bytes = bytes;
    if (st == B2ND_EXEC_SUCCESS && bytes) {
      int64_t start[B2ND_EXEC_MAX_RANK] = {0};
      if (b2nd_set_slice_cbuffer(temporary, sinfo.output_shape, (int64_t)bytes,
                                 start, sinfo.output_shape, out_op.as.array) < 0) {
        st = api_set_error(error, B2ND_EXEC_ERR_EVAL, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Failed writing compressed reduction destination");
      }
    }
    free(temporary);
    if (report) api_copy_out(&local_rep, sizeof(local_rep), B2ND_EXEC_REPORT_V1_SIZE, report, report->struct_size);
    return st;
  } else if (has_array || (has_source && out_op.kind == B2ND_OUTPUT_ARRAY)) {
    if (has_array && has_source) {
      return api_set_error(error, B2ND_EXEC_ERR_UNSUPPORTED, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Mixing compressed arrays and source callbacks is not admitted");
    }
    b2nd_exec_storage_report srep = {0};
    if (out_op.kind == B2ND_OUTPUT_ARRAY) {
      mst = b2nd_exec_sink_array(
          schedule->single, arrays, has_view ? views : NULL, has_source ? sources : NULL, ninputs, out_op.as.array,
          ropts.raise_mask, ropts.max_decode_bytes, ropts.max_gather_bytes,
          jobs_ptr, &srep, &me_err);
    } else if (out_op.kind == B2ND_OUTPUT_VIEW && !out_op.as.view.allow_alias) {
      b2nd_exec_output_view view;
      api_fill_native_output_view(&out_op.as.view, &view);
      mst = b2nd_exec_sink_typed_reader_into(
          schedule->single, B2ND_READ_FULL, arrays, has_view ? views : NULL, ninputs, &view,
          ropts.raise_mask, ropts.max_decode_bytes, ropts.max_gather_bytes,
          jobs_ptr, &srep, &me_err);
    } else {
      return api_set_error(error, B2ND_EXEC_ERR_UNSUPPORTED, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Unsupported output mode for compressed array inputs");
    }
    api_fill_report_storage(&local_rep, &srep);
  } else if (has_source || out_op.kind == B2ND_OUTPUT_SINK) {
    if (ropts.workers > 1) {
      return api_set_error(error, B2ND_EXEC_ERR_UNSUPPORTED, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Multi-worker callback execution is not supported");
    }
    b2nd_exec_callback_report crep = {0};
    if (out_op.kind == B2ND_OUTPUT_SINK) {
      if (!out_op.as.sink.write) {
        return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                             "Sink output requires write callback");
      }
      me_dtype sink_dt = ME_AUTO;
      if (!api_to_me_dtype(out_op.as.sink.dtype, &sink_dt)) {
        return api_set_error(error, B2ND_EXEC_ERR_SIGNATURE, 0, 0, UINT32_MAX, SIZE_MAX,
                             "Invalid sink dtype");
      }
      api_cb_ctx sink_ctx = {out_op.as.sink.context, NULL, out_op.as.sink.write};
      b2nd_exec_sink native_sink = {0};
      native_sink.struct_size = sizeof(native_sink);
      native_sink.dtype = sink_dt;
      native_sink.itemsize = out_op.as.sink.itemsize;
      native_sink.ndim = out_op.as.sink.ndim;
      if (native_sink.ndim <= B2ND_EXEC_MAX_RANK) {
        memcpy(native_sink.shape, out_op.as.sink.shape, native_sink.ndim * sizeof(int64_t));
      }
      native_sink.context = &sink_ctx;
      native_sink.write = api_sink_trampoline;
      mst = b2nd_exec_execute_sources(
          schedule->single, ninputs ? sources : NULL, has_view ? views : NULL, ninputs,
          (me_mut_buffer){0}, &native_sink, ropts.raise_mask,
          ropts.max_gather_bytes, ropts.max_output_bytes, &crep, &me_err);
    } else if (out_op.kind == B2ND_OUTPUT_VIEW && !out_op.as.view.allow_alias) {
      b2nd_exec_output_view out_view;
      api_fill_native_output_view(&out_op.as.view, &out_view);
      mst = b2nd_exec_execute_sources_into(
          schedule->single, ninputs ? sources : NULL, has_view ? views : NULL, ninputs,
          &out_view, ropts.raise_mask, ropts.max_gather_bytes, &crep, &me_err);
    } else {
      return api_set_error(error, B2ND_EXEC_ERR_UNSUPPORTED, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Unsupported output mode for callback sources");
    }
    api_fill_report_cb(&local_rep, &crep);
  } else if (out_op.kind == B2ND_OUTPUT_ARRAY) {
    if (ninputs > 0) {
      b2nd_exec_storage_report srep = {0};
      mst = b2nd_exec_sink_array(
          schedule->single, arrays, views, NULL, ninputs, out_op.as.array,
          ropts.raise_mask, ropts.max_decode_bytes, ropts.max_gather_bytes,
          jobs_ptr, &srep, &me_err);
      api_fill_report_storage(&local_rep, &srep);
    } else {
      /* Zero-input constant plan into compressed array: materialize via scratch buffer. */
      if (!api_admit_sink_array_metadata(out_op.as.array, &pinfo, &sinfo)) {
        return api_set_error(error, B2ND_EXEC_ERR_UNSUPPORTED, 0, 0, UINT32_MAX, SIZE_MAX,
                             "Unsupported compressed sink destination");
      }
      size_t out_bytes = sinfo.output_items * pinfo.itemsize;
      unsigned char *tmp = out_bytes ? malloc(out_bytes) : NULL;
      if (out_bytes && !tmp) {
        return api_set_error(error, B2ND_EXEC_ERR_OOM, 0, 0, UINT32_MAX, SIZE_MAX,
                             "Cannot allocate zero-input sink buffer");
      }
      b2nd_exec_output_view tmp_view = {sizeof(tmp_view), tmp, out_bytes, 0, {0}};
      size_t stride = pinfo.itemsize;
      for (size_t d = sinfo.output_ndim; d-- > 0;) {
        tmp_view.strides[d] = (int64_t)stride;
        stride *= (size_t)sinfo.output_shape[d];
      }
      b2nd_exec_report erep = {0};
      mst = b2nd_exec_execute_into(schedule->single, views, 0, &tmp_view,
                                   ropts.raise_mask, ropts.max_gather_bytes,
                                   jobs_ptr, &erep, &me_err);
      api_fill_report_exec(&local_rep, &erep);
      if (mst == ME_SUCCESS && sinfo.output_items > 0) {
        int64_t start[B2ND_MAX_DIM] = {0};
        if (b2nd_set_slice_cbuffer(tmp, out_op.as.array->shape, (int64_t)out_bytes,
                                   start, out_op.as.array->shape, out_op.as.array) < 0) {
          mst = ME_ERR_EVAL;
          snprintf(me_err.message, sizeof(me_err.message), "Failed writing compressed sink array");
        }
      }
      free(tmp);
    }
  } else {
    b2nd_exec_output_view out_view;
    api_fill_native_output_view(&out_op.as.view, &out_view);
    b2nd_exec_report erep = {0};
    if (out_op.as.view.allow_alias) {
      mst = b2nd_exec_execute_alias(
          schedule->single, views, ninputs, &out_view, out_op.as.view.staging_budget,
          ropts.raise_mask, ropts.max_gather_bytes, jobs_ptr, &erep, &me_err);
    } else {
      mst = b2nd_exec_execute_into(
          schedule->single, views, ninputs, &out_view, ropts.raise_mask,
          ropts.max_gather_bytes, jobs_ptr, &erep, &me_err);
    }
    api_fill_report_exec(&local_rep, &erep);
  }

  if (report) {
    api_copy_out(&local_rep, sizeof(local_rep), B2ND_EXEC_REPORT_V1_SIZE,
                 report, report->struct_size);
  }
  return api_from_me_error(error, mst, &me_err, err_node, err_stage);
}

static bool api_numpy_dtype_str(b2nd_exec_dtype_t dtype, size_t itemsize,
                                char *buf, size_t buf_cap) {
  uint16_t endian = 1;
  char host = *(const unsigned char *)&endian ? '<' : '>';
  switch (dtype) {
    case B2ND_DTYPE_BOOL: snprintf(buf, buf_cap, "|b1"); return true;
    case B2ND_DTYPE_INT8: snprintf(buf, buf_cap, "|i1"); return true;
    case B2ND_DTYPE_UINT8: snprintf(buf, buf_cap, "|u1"); return true;
    case B2ND_DTYPE_INT16: snprintf(buf, buf_cap, "%ci2", host); return true;
    case B2ND_DTYPE_UINT16: snprintf(buf, buf_cap, "%cu2", host); return true;
    case B2ND_DTYPE_INT32: snprintf(buf, buf_cap, "%ci4", host); return true;
    case B2ND_DTYPE_UINT32: snprintf(buf, buf_cap, "%cu4", host); return true;
    case B2ND_DTYPE_INT64: snprintf(buf, buf_cap, "%ci8", host); return true;
    case B2ND_DTYPE_UINT64: snprintf(buf, buf_cap, "%cu8", host); return true;
    case B2ND_DTYPE_FLOAT32: snprintf(buf, buf_cap, "%cf4", host); return true;
    case B2ND_DTYPE_FLOAT64: snprintf(buf, buf_cap, "%cf8", host); return true;
    case B2ND_DTYPE_COMPLEX64: snprintf(buf, buf_cap, "%cc8", host); return true;
    case B2ND_DTYPE_COMPLEX128: snprintf(buf, buf_cap, "%cc16", host); return true;
    case B2ND_DTYPE_BYTES: snprintf(buf, buf_cap, "|S%zu", itemsize); return true;
    case B2ND_DTYPE_STRING:
      if (itemsize % 4) return false;
      snprintf(buf, buf_cap, "=U%zu", itemsize / 4);
      return true;
    default: return false;
  }
}

static b2nd_context_t *api_derive_out_ctx(const b2nd_array_t *const *inputs, size_t ninputs,
                                          size_t out_ndim, const int64_t *out_shape,
                                          b2nd_exec_dtype_t out_dtype, size_t out_itemsize) {
  char dtype_str[32];
  if (!api_numpy_dtype_str(out_dtype, out_itemsize, dtype_str, sizeof(dtype_str))) {
    return NULL;
  }
  blosc2_cparams cparams = BLOSC2_CPARAMS_DEFAULTS;
  if (ninputs > 0 && inputs && inputs[0] && inputs[0]->sc && inputs[0]->sc->cctx) {
    blosc2_cparams inherited;
    if (blosc2_ctx_get_cparams(inputs[0]->sc->cctx, &inherited) == 0) {
      cparams = inherited;
    }
  }
  cparams.typesize = (int32_t)out_itemsize;
  cparams.blocksize = 0;
  cparams.prefilter = NULL;
  cparams.preparams = NULL;
  cparams.use_dict = 0;
  if (cparams.compcode >= BLOSC_LAST_CODEC) {
    cparams.compcode = BLOSC2_CPARAMS_DEFAULTS.compcode;
  }
  for (size_t f = 0; f < BLOSC2_MAX_FILTERS; f++) {
    if (!b2nd_compute_filter(cparams.filters[f])) {
      memcpy(cparams.filters, BLOSC2_CPARAMS_DEFAULTS.filters, sizeof(cparams.filters));
      memcpy(cparams.filters_meta, BLOSC2_CPARAMS_DEFAULTS.filters_meta,
             sizeof(cparams.filters_meta));
      break;
    }
  }
  blosc2_storage storage = BLOSC2_STORAGE_DEFAULTS;
  storage.cparams = &cparams;

  int32_t chunkshape[B2ND_MAX_DIM] = {0};
  int32_t blockshape[B2ND_MAX_DIM] = {0};
  bool copied_geom = false;
  if (inputs) {
    for (size_t i = 0; i < ninputs; i++) {
      const b2nd_array_t *a = inputs[i];
      if (!a || (size_t)a->ndim != out_ndim) {
        continue;
      }
      bool match = true;
      for (size_t d = 0; d < out_ndim; d++) {
        if (a->shape[d] != out_shape[d]) {
          match = false;
          break;
        }
      }
      if (match) {
        int32_t bn = 1;
        bool fits = true;
        for (size_t d = 0; d < out_ndim; d++) {
          chunkshape[d] = a->chunkshape[d];
          blockshape[d] = a->blockshape[d];
          if (out_shape[d] > 0 && !blosc2_checked_mul_i32_nonneg(bn, blockshape[d], &bn)) {
            fits = false;
          }
        }
        int32_t bbytes = 0;
        if (fits && blosc2_checked_mul_i32_nonneg(bn, cparams.typesize, &bbytes)) {
          copied_geom = true;
          break;
        }
      }
    }
  }
  if (!copied_geom && out_ndim > 0) {
    int64_t max_chunk_items = 262144;
    int64_t max_block_items = 4096;
    if (out_itemsize > 0) {
      int64_t cap = ((int64_t)1024 * 1024) / (int64_t)out_itemsize;
      if (cap >= 1 && cap < max_chunk_items) {
        max_chunk_items = cap;
      }
      int64_t bcap = ((int64_t)32 * 1024) / (int64_t)out_itemsize;
      if (bcap >= 1 && bcap < max_block_items) {
        max_block_items = bcap;
      }
    }
    int64_t cprod = 1, bprod = 1;
    for (size_t d = out_ndim; d-- > 0;) {
      if (out_shape[d] == 0) {
        chunkshape[d] = 0;
        blockshape[d] = 0;
        continue;
      }
      int64_t cbudget = max_chunk_items / cprod;
      if (cbudget < 1) cbudget = 1;
      int64_t cs = out_shape[d] < cbudget ? out_shape[d] : cbudget;
      if (cs > INT32_MAX) cs = INT32_MAX;
      chunkshape[d] = (int32_t)cs;
      cprod *= cs;

      int64_t bbudget = max_block_items / bprod;
      if (bbudget < 1) bbudget = 1;
      int64_t bs = cs < bbudget ? cs : bbudget;
      if (bs > INT32_MAX) bs = INT32_MAX;
      blockshape[d] = (int32_t)bs;
      bprod *= bs;
    }
  }
  return b2nd_create_ctx(&storage, (int8_t)out_ndim, out_shape, chunkshape,
                         blockshape, dtype_str, DTYPE_NUMPY_FORMAT, NULL, 0);
}

b2nd_exec_status_t b2nd_eval(const char *source, const char *const *names,
                             const b2nd_array_t *const *inputs, size_t ninputs,
                             const b2nd_eval_options_t *options,
                             b2nd_array_t **out, b2nd_exec_error_t *error) {
  if (out) {
    *out = NULL;
  }
  api_clear_error(error);
  if (!out || !source || (ninputs && (!inputs || !names)) || ninputs > B2ND_EXEC_MAX_INPUTS) {
    return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                         "Invalid b2nd_eval arguments");
  }
  b2nd_eval_options_t ev = B2ND_EVAL_OPTIONS_INITIALIZER;
  if (options) {
    if (!api_copy_in(options, options->struct_size, B2ND_EVAL_OPTIONS_V1_SIZE,
                     &ev, sizeof(ev))) {
      return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Invalid eval options struct_size");
    }
  }
  b2nd_expr_options_t xopts = B2ND_EXPR_OPTIONS_INITIALIZER;
  if (ev.expr_options) {
    if (!api_copy_in(ev.expr_options, ev.expr_options->struct_size, B2ND_EXPR_OPTIONS_V1_SIZE,
                     &xopts, sizeof(xopts))) {
      return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Invalid expression options struct_size");
    }
  }
  b2nd_reduce_options_t ropts = B2ND_REDUCE_OPTIONS_INITIALIZER;
  if (xopts.reduce) {
    b2nd_exec_status_t rst = api_read_reduce_opts(xopts.reduce, &ropts, error);
    if (rst != B2ND_EXEC_SUCCESS) {
      return rst;
    }
  }
  bool has_where = ropts.has_where_slot;
  if (has_where && !ninputs) {
    return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                         "Reduction where mask requires an explicit Boolean trailing input");
  }

  b2nd_exec_input_meta_t metas[B2ND_EXEC_MAX_INPUTS];
  b2nd_exec_input_spec_t specs[B2ND_EXEC_MAX_INPUTS] = {{0}};
  b2nd_operand_t operands[B2ND_EXEC_MAX_INPUTS];
  for (size_t i = 0; i < ninputs; i++) {
    b2nd_exec_status_t st = api_array_meta(inputs[i], &metas[i], error);
    if (st != B2ND_EXEC_SUCCESS) {
      return st;
    }
    specs[i].name = names[i];
    specs[i].dtype = metas[i].dtype;
    specs[i].itemsize = metas[i].itemsize;
    operands[i] = (b2nd_operand_t)B2ND_OPERAND_INITIALIZER;
    operands[i].kind = B2ND_OPERAND_ARRAY;
    operands[i].as.array = inputs[i];
  }
  size_t expr_ninputs = has_where ? ninputs - 1 : ninputs;
  if (has_where && metas[ninputs - 1].dtype != B2ND_DTYPE_BOOL) {
    return api_set_error(error, B2ND_EXEC_ERR_SIGNATURE, 0, 0, UINT32_MAX, SIZE_MAX,
                         "Reduction where mask input must be bool");
  }

  b2nd_plan_t *plan = NULL;
  b2nd_exec_status_t st = b2nd_plan_from_expr(
      source, expr_ninputs ? specs : NULL, expr_ninputs,
      ev.exec_options, ev.expr_options, &plan, error);
  if (st != B2ND_EXEC_SUCCESS) {
    return st;
  }
  b2nd_schedule_t *sched = NULL;
  st = b2nd_schedule_create(plan, ninputs ? metas : NULL, ninputs,
                            ev.schedule_options, &sched, error);
  if (st != B2ND_EXEC_SUCCESS) {
    b2nd_plan_free(plan);
    return st;
  }
  b2nd_plan_info_t pinfo = B2ND_PLAN_INFO_INITIALIZER;
  b2nd_schedule_info_t sinfo = B2ND_SCHEDULE_INFO_INITIALIZER;
  b2nd_plan_describe(plan, &pinfo);
  b2nd_schedule_describe(sched, &sinfo);

  b2nd_context_t *owned_ctx = NULL;
  b2nd_context_t *use_ctx = ev.out_ctx;
  if (!use_ctx) {
    owned_ctx = api_derive_out_ctx(inputs, ninputs, sinfo.output_ndim,
                                   sinfo.output_shape, pinfo.dtype, pinfo.itemsize);
    if (!owned_ctx) {
      b2nd_schedule_free(sched);
      b2nd_plan_free(plan);
      return api_set_error(error, B2ND_EXEC_ERR_UNSUPPORTED, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Cannot derive output b2nd context");
    }
    use_ctx = owned_ctx;
  }

  b2nd_array_t *dst = NULL;
  if (!pinfo.reduction && sinfo.output_ndim >= 1 && ninputs > 0) {
    if (b2nd_uninit(use_ctx, &dst) != BLOSC2_ERROR_SUCCESS) {
      if (owned_ctx) b2nd_free_ctx(owned_ctx);
      b2nd_schedule_free(sched);
      b2nd_plan_free(plan);
      return api_set_error(error, B2ND_EXEC_ERR_OOM, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Cannot allocate output b2nd_array_t");
    }
    b2nd_output_t out_desc = B2ND_OUTPUT_INITIALIZER;
    out_desc.kind = B2ND_OUTPUT_ARRAY;
    out_desc.as.array = dst;
    st = b2nd_execute(sched, operands, ninputs, &out_desc, ev.run_options, ev.report, error);
    if (st != B2ND_EXEC_SUCCESS) {
      b2nd_free(dst);
      dst = NULL;
    }
  } else {
    size_t out_bytes = sinfo.output_items * pinfo.itemsize;
    unsigned char *buf = out_bytes ? malloc(out_bytes) : NULL;
    if (out_bytes && !buf) {
      if (owned_ctx) b2nd_free_ctx(owned_ctx);
      b2nd_schedule_free(sched);
      b2nd_plan_free(plan);
      return api_set_error(error, B2ND_EXEC_ERR_OOM, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Cannot allocate temporary evaluation output buffer");
    }
    b2nd_output_t out_desc = B2ND_OUTPUT_INITIALIZER;
    out_desc.kind = B2ND_OUTPUT_VIEW;
    out_desc.as.view = (b2nd_output_view_t){.base = buf, .capacity = out_bytes};
    size_t stride = pinfo.itemsize;
    for (size_t d = sinfo.output_ndim; d-- > 0;) {
      out_desc.as.view.strides[d] = (int64_t)stride;
      stride *= (size_t)sinfo.output_shape[d];
    }
    st = b2nd_execute(sched, ninputs ? operands : NULL, ninputs, &out_desc,
                      ev.run_options, ev.report, error);
    if (st == B2ND_EXEC_SUCCESS) {
      int rc = out_bytes
          ? b2nd_from_cbuffer(use_ctx, &dst, buf, (int64_t)out_bytes)
          : b2nd_empty(use_ctx, &dst);
      if (rc != BLOSC2_ERROR_SUCCESS) {
        if (dst) b2nd_free(dst);
        dst = NULL;
        st = api_set_error(error, B2ND_EXEC_ERR_EVAL, 0, 0, UINT32_MAX, SIZE_MAX,
                             "Cannot materialize b2nd_array_t result");
      }
    }
    free(buf);
  }

  if (owned_ctx) {
    b2nd_free_ctx(owned_ctx);
  }
  b2nd_schedule_free(sched);
  b2nd_plan_free(plan);
  if (st == B2ND_EXEC_SUCCESS) {
    *out = dst;
  }
  return st;
}

b2nd_exec_status_t b2nd_eval_into(const char *source, const char *const *names,
                                  const b2nd_operand_t *inputs, size_t ninputs,
                                  const b2nd_eval_options_t *options,
                                  const b2nd_output_t *output,
                                  b2nd_exec_error_t *error) {
  api_clear_error(error);
  if (!source || !output || (ninputs && (!inputs || !names)) || ninputs > B2ND_EXEC_MAX_INPUTS) {
    return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                         "Invalid b2nd_eval_into arguments");
  }
  b2nd_eval_options_t ev = B2ND_EVAL_OPTIONS_INITIALIZER;
  if (options) {
    if (!api_copy_in(options, options->struct_size, B2ND_EVAL_OPTIONS_V1_SIZE,
                     &ev, sizeof(ev))) {
      return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Invalid eval options struct_size");
    }
  }
  b2nd_expr_options_t xopts = B2ND_EXPR_OPTIONS_INITIALIZER;
  if (ev.expr_options) {
    if (!api_copy_in(ev.expr_options, ev.expr_options->struct_size, B2ND_EXPR_OPTIONS_V1_SIZE,
                     &xopts, sizeof(xopts))) {
      return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Invalid expression options struct_size");
    }
  }
  b2nd_reduce_options_t ropts = B2ND_REDUCE_OPTIONS_INITIALIZER;
  if (xopts.reduce) {
    b2nd_exec_status_t rst = api_read_reduce_opts(xopts.reduce, &ropts, error);
    if (rst != B2ND_EXEC_SUCCESS) {
      return rst;
    }
  }
  bool has_where = ropts.has_where_slot;
  if (has_where && !ninputs) {
    return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                         "Reduction where mask requires an explicit Boolean trailing input");
  }

  b2nd_exec_input_meta_t metas[B2ND_EXEC_MAX_INPUTS];
  b2nd_exec_input_spec_t specs[B2ND_EXEC_MAX_INPUTS] = {{0}};
  for (size_t i = 0; i < ninputs; i++) {
    b2nd_operand_t op = B2ND_OPERAND_INITIALIZER;
    if (!api_copy_in(&inputs[i], inputs[i].struct_size, B2ND_OPERAND_V1_SIZE,
                     &op, sizeof(op)) ||
        op.kind < B2ND_OPERAND_ARRAY || op.kind > B2ND_OPERAND_SOURCE) {
      return api_set_error(error, B2ND_EXEC_ERR_INVALID_ARG, 0, 0, UINT32_MAX, SIZE_MAX,
                           "Invalid operand descriptor");
    }
    metas[i] = (b2nd_exec_input_meta_t)B2ND_EXEC_INPUT_META_INITIALIZER;
    if (op.kind == B2ND_OPERAND_ARRAY) {
      b2nd_exec_status_t st = api_array_meta(op.as.array, &metas[i], error);
      if (st != B2ND_EXEC_SUCCESS) {
        return st;
      }
    } else if (op.kind == B2ND_OPERAND_VIEW) {
      if (op.as.view.dtype == B2ND_DTYPE_AUTO || op.as.view.ndim > B2ND_EXEC_MAX_RANK) {
        return api_set_error(error, B2ND_EXEC_ERR_SIGNATURE, 0, 0, UINT32_MAX, SIZE_MAX,
                             "b2nd_eval_into view operands require explicit dtype and rank");
      }
      size_t width = 0;
      b2nd_exec_status_t st = api_resolve_itemsize(op.as.view.dtype, op.as.view.itemsize,
                                                   &width, error);
      if (st != B2ND_EXEC_SUCCESS) {
        return st;
      }
      metas[i].dtype = op.as.view.dtype;
      metas[i].itemsize = width;
      metas[i].ndim = op.as.view.ndim;
      memcpy(metas[i].shape, op.as.view.shape, op.as.view.ndim * sizeof(int64_t));
    } else {
      if (op.as.source.dtype == B2ND_DTYPE_AUTO || op.as.source.ndim > B2ND_EXEC_MAX_RANK) {
        return api_set_error(error, B2ND_EXEC_ERR_SIGNATURE, 0, 0, UINT32_MAX, SIZE_MAX,
                             "Invalid source operand dtype or rank");
      }
      size_t width = 0;
      b2nd_exec_status_t st = api_resolve_itemsize(op.as.source.dtype, op.as.source.itemsize,
                                                   &width, error);
      if (st != B2ND_EXEC_SUCCESS) {
        return st;
      }
      metas[i].dtype = op.as.source.dtype;
      metas[i].itemsize = width;
      metas[i].ndim = op.as.source.ndim;
      memcpy(metas[i].shape, op.as.source.shape, op.as.source.ndim * sizeof(int64_t));
    }
    specs[i].name = names[i];
    specs[i].dtype = metas[i].dtype;
    specs[i].itemsize = metas[i].itemsize;
  }

  size_t expr_ninputs = has_where ? ninputs - 1 : ninputs;
  if (has_where && metas[ninputs - 1].dtype != B2ND_DTYPE_BOOL) {
    return api_set_error(error, B2ND_EXEC_ERR_SIGNATURE, 0, 0, UINT32_MAX, SIZE_MAX,
                         "Reduction where mask input must be bool");
  }
  b2nd_plan_t *plan = NULL;
  b2nd_exec_status_t st = b2nd_plan_from_expr(
      source, expr_ninputs ? specs : NULL, expr_ninputs,
      ev.exec_options, ev.expr_options, &plan, error);
  if (st != B2ND_EXEC_SUCCESS) {
    return st;
  }
  b2nd_schedule_t *sched = NULL;
  st = b2nd_schedule_create(plan, ninputs ? metas : NULL, ninputs,
                            ev.schedule_options, &sched, error);
  if (st == B2ND_EXEC_SUCCESS) {
    st = b2nd_execute(sched, inputs, ninputs, output, ev.run_options, ev.report, error);
  }
  b2nd_schedule_free(sched);
  b2nd_plan_free(plan);
  return st;
}

#endif /* BLOSC2_HAVE_MINIEXPR */

int64_t b2nd_candidate_segments(const uint8_t *mask, size_t count, size_t chunk,
                                size_t length, size_t items, int64_t *ids, size_t capacity) {
  if (!chunk || !length || (count && !mask) || items > (size_t)INT64_MAX) return BLOSC2_ERROR_INVALID_PARAM;
  size_t cols = 1 + (chunk - 1) / length, rows = items ? 1 + (items - 1) / chunk : 0;
  if (count % cols || count / cols != rows) return BLOSC2_ERROR_INVALID_PARAM;
  size_t n = 0, previous = SIZE_MAX;
  for (size_t k = 0; k < count; k++) {
    if (!mask[k]) continue;
    size_t base = k / cols * chunk, local = k % cols * length;
    size_t extent = items - base < chunk ? items - base : chunk;
    if (local >= extent) continue;
    size_t span = extent - local < length ? extent - local : length;
    size_t start = base + local, last = (start + span - 1) / length;
    for (size_t id = start / length; id <= last; id++) {
      if (id == previous) continue;
      if (ids) {
        if (n >= capacity) return BLOSC2_ERROR_INVALID_PARAM;
        ids[n] = (int64_t)id;
      }
      previous = id;
      n++;
    }
  }
  return (int64_t)n;
}
