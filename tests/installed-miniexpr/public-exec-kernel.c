#undef NDEBUG
#include <b2nd_exec_kernel.h>

#include <assert.h>
#include <math.h>
#include <string.h>

static void check_stored_generator(void) {
  me_signature sig = ME_SIGNATURE_INITIALIZER;
  sig.output_dtype = ME_INT64;
  sig.cardinality = ME_ELEMENTWISE;
  sig.context_ndim = 1;
  me_kernel *kernel = NULL;
  assert(me_prepare_menudet("0.1", "def k():\n    return _flat_idx + block_sum(_flat_idx)\n",
                            &sig, NULL, &kernel, NULL) == ME_SUCCESS);
  b2nd_plan_t *plan = NULL;
  assert(b2nd_plan_from_kernel(&kernel, true, NULL, &plan, NULL) == 0);
  b2nd_partition_spec_t groups = B2ND_PARTITION_SPEC_INITIALIZER;
  groups.ndim = 1;
  groups.domain[0] = 9;
  groups.partitions[0] = 2;
  b2nd_schedule_options_t opts = B2ND_SCHEDULE_OPTIONS_INITIALIZER;
  opts.partition_spec = &groups;
  b2nd_schedule_t *schedule = NULL;
  assert(b2nd_schedule_create(plan, NULL, 0, &opts, &schedule, NULL) == 0);
  b2nd_schedule_t *rows = NULL;
  groups.independent_rows = true;
  assert(b2nd_schedule_create(plan, NULL, 0, &opts, &rows, NULL) == B2ND_EXEC_ERR_INVALID_ARG);
  groups.ndim = 2;
  groups.domain[0] = 4;
  groups.domain[1] = groups.partitions[1] = 3;
  assert(b2nd_schedule_create(plan, NULL, 0, &opts, &rows, NULL) == B2ND_EXEC_ERR_INVALID_ARG);
  groups.partitions[0] = 1;
  assert(!b2nd_schedule_create(plan, NULL, 0, &opts, &rows, NULL));
  b2nd_source_t batch = {0};
  assert(!b2nd_bind_partitions(rows, NULL, 0, 3 * sizeof(int64_t), &batch));
  b2nd_schedule_free(rows);
  size_t pick[] = {11, 0, 7, 3};
  int64_t local[4], want[] = {5, 3, 4, 3};
  assert(!batch.read(batch.context, pick, 4, local, sizeof(local), NULL));
  assert(!memcmp(local, want, sizeof(want)));
  b2nd_release_views(&batch, 1, NULL);
  groups.domain[0] = 9;
  b2nd_plan_free(plan);
  blosc2_storage storage = BLOSC2_STORAGE_DEFAULTS;
  blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
  cp.typesize = 8;
  storage.cparams = &cp;
  for (int test = 0; test < 3; ++test) {
    int32_t chunk = test ? 4 : 3;
    cp.clevel = test == 2 ? 0 : 5;
    int32_t block = 2;
    b2nd_context_t *ctx = b2nd_create_ctx(&storage, 1, groups.domain, &chunk, &block, "=i8", 0, NULL, 0);
    b2nd_output_t out = B2ND_OUTPUT_INITIALIZER;
    assert(ctx && b2nd_empty(ctx, &out.as.array) == 0);
    b2nd_free_ctx(ctx);
    b2nd_run_options_t run = B2ND_RUN_OPTIONS_INITIALIZER;
    run.workers = 2;
    b2nd_exec_report_t report = B2ND_EXEC_REPORT_INITIALIZER;
    assert(b2nd_execute(schedule, NULL, 0, &out, &run, &report, NULL) == 0);
    int64_t actual[9], expected[] = {1, 2, 7, 8, 13, 14, 19, 20, 16};
    assert(b2nd_to_cbuffer(out.as.array, actual, sizeof(actual)) == 0);
    assert(!memcmp(actual, expected, sizeof(actual)) && report.write_calls == 3 && !report.decodes);
    /* A raw fallback on these short chunks must not replay a block. */
    assert(report.evaluated_groups == (chunk == 4 ? 5 : 6) && report.tasks <= 2);
    b2nd_free(out.as.array);
  }
  b2nd_source_t src = {0};
  assert(b2nd_bind_partitions(schedule, NULL, 0, 7, &src) == B2ND_EXEC_ERR_UNSUPPORTED);
  assert(!b2nd_bind_partitions(schedule, NULL, 0, 3 * sizeof(int64_t), &src));
  b2nd_schedule_free(schedule);
  size_t indexes[] = {7, 1, 2, 8, 0, 9};
  int64_t actual[5], expected[] = {20, 2, 7, 16, 1};
  assert(src.ndim == 1 && src.shape[0] == 9 && src.dtype == B2ND_DTYPE_INT64);
  assert(src.read(src.context, indexes, 5, actual, sizeof(actual) - 1, NULL) == B2ND_EXEC_ERR_INVALID_ARG);
  assert(src.read(src.context, indexes+5, 1, actual, sizeof(actual), NULL) == B2ND_EXEC_ERR_INVALID_ARG);
  assert(!src.read(src.context, indexes, 5, actual, sizeof(actual), NULL));
  assert(!memcmp(actual, expected, sizeof(expected)));
  b2nd_release_views(&src, 1, NULL);
}

int main(void) {
  blosc2_init();
  check_stored_generator();
  b2nd_exec_error_t err = B2ND_EXEC_ERROR_INITIALIZER;

  me_input_spec in_spec = {"x", ME_FLOAT64, sizeof(double)};
  me_signature sig = ME_SIGNATURE_INITIALIZER;
  sig.inputs = &in_spec;
  sig.ninputs = 1;
  sig.output_dtype = ME_FLOAT64;
  sig.cardinality = ME_ELEMENTWISE;

  me_kernel *owned = NULL;
  assert(me_prepare_menudet("0.2", "def f(x):\n    return x * 2.0 + 1.0\n",
                            &sig, NULL, &owned, NULL) == ME_SUCCESS);

  /* Failure on take_ownership=true must leave caller's kernel pointer untouched. */
  b2nd_reduce_options_t bad_ropts = B2ND_REDUCE_OPTIONS_INITIALIZER;
  bad_ropts.reduction = B2ND_REDUCTION_VAR;
  bad_ropts.ddof = NAN;
  b2nd_plan_t *plan = NULL;
  assert(b2nd_plan_from_kernel(&owned, true, &bad_ropts, &plan, &err) ==
         B2ND_EXEC_ERR_INVALID_ARG);
  assert(owned != NULL && plan == NULL);

  /* Success on take_ownership=true transfers ownership and clears caller pointer. */
  assert(b2nd_plan_from_kernel(&owned, true, NULL, &plan, &err) == B2ND_EXEC_SUCCESS);
  assert(owned == NULL && plan != NULL);

  double x[4] = {1.0, 2.0, 3.0, 4.0};
  double out[4] = {0};
  b2nd_exec_input_meta_t meta = B2ND_EXEC_INPUT_META_INITIALIZER;
  meta.dtype = B2ND_DTYPE_FLOAT64;
  meta.itemsize = sizeof(double);
  meta.ndim = 1;
  meta.shape[0] = 4;

  b2nd_schedule_t *sched = NULL;
  assert(b2nd_schedule_create(plan, &meta, 1, NULL, &sched, &err) == B2ND_EXEC_SUCCESS);
  b2nd_partition_spec_t spec = B2ND_PARTITION_SPEC_INITIALIZER;
  spec.ndim = 2;
  spec.partitions[0] = 2;
  spec.partitions[1] = 3;
  spec.has_selection = true;
  spec.domain[0] = spec.sel_stop[0] = 3;
  spec.domain[1] = spec.sel_stop[1] = 4;
  spec.sel_step[1] = -2;
  b2nd_schedule_options_t opts = B2ND_SCHEDULE_OPTIONS_INITIALIZER;
  opts.partition_spec = &spec;
  b2nd_schedule_t *ps = NULL;
  assert(!b2nd_schedule_create(plan, &meta, 1, &opts, &ps, &err));
  b2nd_plan_free(plan);

  b2nd_operand_t in_op = B2ND_OPERAND_INITIALIZER;
  in_op.kind = B2ND_OPERAND_VIEW;
  in_op.as.view = (b2nd_view_t){.base = x, .capacity = sizeof(x)};
  in_op.as.view.strides[0] = sizeof(double);
  for (size_t cache = 1; cache <= 6; cache++) {
    b2nd_source_t src;
    assert(!b2nd_bind_partitions(ps, &in_op, 1, cache * sizeof(double), &src));
    size_t indexes[] = {0, 1, 2, 3, 4, 5};
    double values[6];
    assert(!src.read(src.context, indexes, 6, values, sizeof(values), &err));
    for (size_t i = 0; i < 6; i++) assert(values[i] == (i % 2 ? 5 : 9));
    b2nd_release_views(&src, 1, NULL);
  }
  b2nd_schedule_free(ps);

  b2nd_output_t out_op = B2ND_OUTPUT_INITIALIZER;
  out_op.kind = B2ND_OUTPUT_VIEW;
  out_op.as.view = (b2nd_output_view_t){.base = out, .capacity = sizeof(out)};
  out_op.as.view.strides[0] = sizeof(double);

  assert(b2nd_execute(sched, &in_op, 1, &out_op, NULL, NULL, &err) == B2ND_EXEC_SUCCESS);
  for (int i = 0; i < 4; i++) {
    assert(fabs(out[i] - (x[i] * 2.0 + 1.0)) < 1e-12);
  }
  b2nd_schedule_free(sched);

  /* Borrowed kernel + masked sum reduction with explicit accumulator */
  me_kernel *borrowed = NULL;
  assert(me_prepare_formula("x", &sig, NULL, &borrowed, NULL) == ME_SUCCESS);
  b2nd_reduce_options_t ropts = B2ND_REDUCE_OPTIONS_INITIALIZER;
  ropts.reduction = B2ND_REDUCTION_SUM;
  ropts.has_where_slot = true;
  ropts.accumulator = B2ND_DTYPE_FLOAT64;
  assert(b2nd_plan_from_kernel(&borrowed, false, &ropts, &plan, &err) == B2ND_EXEC_SUCCESS);
  assert(borrowed != NULL);

  b2nd_exec_input_meta_t metas[2] = {meta, B2ND_EXEC_INPUT_META_INITIALIZER};
  metas[1].dtype = B2ND_DTYPE_BOOL;
  metas[1].itemsize = 1;
  metas[1].ndim = 1;
  metas[1].shape[0] = 4;
  assert(b2nd_schedule_create(plan, metas, 2, NULL, &sched, &err) == B2ND_EXEC_SUCCESS);
  b2nd_plan_free(plan);

  uint8_t mask[4] = {1, 0, 1, 0};
  b2nd_operand_t ops[2] = {in_op, B2ND_OPERAND_INITIALIZER};
  ops[1].kind = B2ND_OPERAND_VIEW;
  ops[1].as.view = (b2nd_view_t){.base = mask, .capacity = sizeof(mask)};
  ops[1].as.view.strides[0] = 1;

  double total = 0.0;
  out_op.as.view.base = &total;
  out_op.as.view.capacity = sizeof(total);
  out_op.as.view.strides[0] = 0;
  assert(b2nd_execute(sched, ops, 2, &out_op, NULL, NULL, &err) == B2ND_EXEC_SUCCESS);
  assert(total == 4.0);

  b2nd_schedule_free(sched);
  me_kernel_free(borrowed);
  me_signature gen = ME_SIGNATURE_INITIALIZER;
  gen.cardinality = ME_ELEMENTWISE;
  gen.context_ndim = 1;
  gen.output_dtype = ME_INT64;
  assert(me_prepare_menudet("0.1", "def generate():\n    return _flat_idx\n", &gen, NULL, &owned, NULL) == ME_SUCCESS);
  blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
  cp.typesize = 8;
  blosc2_storage storage = {.cparams = &cp};
  int64_t shape[] = {5, 6}, values[30];
  int32_t chunks[] = {3, 4}, blocks[] = {2, 2};
  b2nd_context_t *ctx = b2nd_create_ctx(&storage, 2, shape, chunks, blocks, "=i8", 0, NULL, 0);
  b2nd_array_t *array;
  assert(ctx && b2nd_generate_flat(ctx, &array, owned) == 0);
  assert(b2nd_to_cbuffer(array, values, sizeof(values)) == 0);
  for (int i = 0; i < 5; i++)
    for (int j = 0; j < 6; j++)
      assert(values[i*6+j] == (i-i%3)*6 + (i%3)*(j < 4 ? 4 : 2) + j);
  b2nd_free(array);
  b2nd_free_ctx(ctx);
  me_kernel_free(owned);
  blosc2_destroy();
  return 0;
}
