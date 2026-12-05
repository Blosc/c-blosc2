#undef NDEBUG
#include <b2nd_exec.h>

#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static void automatic_schedule_contract(void) {
  const size_t count = 300003;
  int32_t *values = malloc(count * sizeof(*values));
  assert(values);
  for (size_t i = 0; i < count; i++) values[i] = 1;
  b2nd_exec_input_spec_t spec = {"x", B2ND_DTYPE_INT32, 0};
  b2nd_expr_options_t expr = B2ND_EXPR_OPTIONS_INITIALIZER;
  b2nd_reduce_options_t reduce = B2ND_REDUCE_OPTIONS_INITIALIZER;
  reduce.reduction = B2ND_REDUCTION_SUM;
  expr.reduce = &reduce;
  b2nd_exec_error_t error = B2ND_EXEC_ERROR_INITIALIZER;
  b2nd_plan_t *plan = NULL;
  assert(b2nd_plan_from_expr("x + x", &spec, 1, NULL, &expr, &plan, &error) == B2ND_EXEC_SUCCESS);
  b2nd_exec_input_meta_t meta = B2ND_EXEC_INPUT_META_INITIALIZER;
  meta.dtype = B2ND_DTYPE_INT32;
  meta.itemsize = 4;
  meta.ndim = 1;
  meta.shape[0] = (int64_t)count;
  b2nd_schedule_options_t sopts = B2ND_SCHEDULE_OPTIONS_INITIALIZER;
  sopts.tile_items = 0;
  sopts.pairwise_sum = true;
  b2nd_schedule_t *schedule = NULL;
  assert(b2nd_schedule_create(plan, &meta, 1, &sopts, &schedule, &error) == B2ND_EXEC_SUCCESS);
  b2nd_schedule_info_t sinfo = B2ND_SCHEDULE_INFO_INITIALIZER;
  assert(b2nd_schedule_describe(schedule, &sinfo) == B2ND_EXEC_SUCCESS);
  assert(sinfo.tile_items > 0 && !sinfo.pairwise_sum);
  b2nd_operand_t input = B2ND_OPERAND_INITIALIZER;
  input.kind = B2ND_OPERAND_VIEW;
  input.as.view.base = values;
  input.as.view.capacity = count * sizeof(*values);
  input.as.view.strides[0] = sizeof(*values);
  int64_t result = 0;
  b2nd_output_t output = B2ND_OUTPUT_INITIALIZER;
  output.kind = B2ND_OUTPUT_VIEW;
  output.as.view.base = &result;
  output.as.view.capacity = sizeof(result);
  b2nd_run_options_t run = B2ND_RUN_OPTIONS_INITIALIZER;
  for (size_t limit = 1; limit <= 4; limit *= 4) {
    run.workers = limit;
    b2nd_exec_report_t report = B2ND_EXEC_REPORT_INITIALIZER;
    assert(b2nd_execute(schedule, &input, 1, &output, &run, &report, &error) == B2ND_EXEC_SUCCESS);
    assert(result == (int64_t)count * 2);
#ifdef _WIN32
    assert(report.tasks == 1);
#else
    assert(report.tasks == (limit == 1 ? 1 : 2));
#endif
  }
  output.as.view.base = values;
  b2nd_exec_report_t alias_report = B2ND_EXEC_REPORT_INITIALIZER;
  assert(b2nd_execute(schedule, &input, 1, &output, &run, &alias_report, &error) == B2ND_EXEC_SUCCESS);
  memcpy(&result, values, sizeof(result));
  assert(result == (int64_t)count * 2 && alias_report.staging_bytes == sizeof(result));
  values[0] = values[1] = 1;
  output.as.view.base = &result;
  b2nd_schedule_free(schedule);
  b2nd_plan_free(plan);
  /* An ordered product treats the same worker request as a serial preference. */
  reduce.reduction = B2ND_REDUCTION_PROD;
  assert(b2nd_plan_from_expr("x", &spec, 1, NULL, &expr, &plan, &error) == B2ND_EXEC_SUCCESS);
  assert(b2nd_schedule_create(plan, &meta, 1, &sopts, &schedule, &error) == B2ND_EXEC_SUCCESS);
  b2nd_exec_report_t report = B2ND_EXEC_REPORT_INITIALIZER;
  assert(b2nd_execute(schedule, &input, 1, &output, &run, &report, &error) == B2ND_EXEC_SUCCESS);
  assert(result == 1 && report.tasks == 1);
  b2nd_schedule_free(schedule);
  b2nd_plan_free(plan);
  free(values);
}

static void compressed_reduction_sink_contract(void) {
  int32_t values[] = {1, 2, 3, 4};
  b2nd_exec_input_spec_t spec = {"x", B2ND_DTYPE_INT32, 0};
  b2nd_exec_input_meta_t meta = B2ND_EXEC_INPUT_META_INITIALIZER;
  meta.dtype = B2ND_DTYPE_INT32;
  meta.itemsize = 4;
  meta.ndim = 1;
  meta.shape[0] = 4;
  b2nd_operand_t input = B2ND_OPERAND_INITIALIZER;
  input.kind = B2ND_OPERAND_VIEW;
  input.as.view.base = values;
  input.as.view.capacity = sizeof(values);
  input.as.view.strides[0] = 4;
  blosc2_storage input_storage = BLOSC2_STORAGE_DEFAULTS;
  blosc2_cparams input_cp = BLOSC2_CPARAMS_DEFAULTS;
  input_cp.typesize = 4;
  input_storage.cparams = &input_cp;
  int64_t input_shape[] = {4};
  int32_t input_chunks[] = {3}, input_blocks[] = {2};
  b2nd_context_t *input_ctx = b2nd_create_ctx(&input_storage, 1, input_shape, input_chunks,
                                            input_blocks, "=i4", 0, NULL, 0);
  b2nd_array_t *input_array = NULL;
  assert(input_ctx && b2nd_from_cbuffer(input_ctx, &input_array, values, sizeof(values)) == 0);
  b2nd_free_ctx(input_ctx);
  b2nd_operand_t stored_input = B2ND_OPERAND_INITIALIZER;
  stored_input.kind = B2ND_OPERAND_ARRAY;
  stored_input.as.array = input_array;
  b2nd_expr_options_t expr = B2ND_EXPR_OPTIONS_INITIALIZER;
  b2nd_reduce_options_t reduce = B2ND_REDUCE_OPTIONS_INITIALIZER;
  reduce.keepdims = true;
  expr.reduce = &reduce;
  b2nd_exec_error_t error = B2ND_EXEC_ERROR_INITIALIZER;
  const b2nd_reduction_kind_t ops[] = {B2ND_REDUCTION_SUM, B2ND_REDUCTION_MEAN,
                                      B2ND_REDUCTION_VAR, B2ND_REDUCTION_STD};
  const double expected[] = {10, 2.5, 1.25, 1.1180339887498948482};
  for (size_t op = 0; op < 4; op++) {
    reduce.reduction = ops[op];
    b2nd_plan_t *plan = NULL;
    b2nd_schedule_t *schedule = NULL;
    assert(b2nd_plan_from_expr("x", &spec, 1, NULL, &expr, &plan, &error) == B2ND_EXEC_SUCCESS);
    assert(b2nd_schedule_create(plan, &meta, 1, NULL, &schedule, &error) == B2ND_EXEC_SUCCESS);
    blosc2_storage storage = BLOSC2_STORAGE_DEFAULTS;
    blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
    cp.typesize = 8;
    storage.cparams = &cp;
    int64_t shape[] = {1};
    int32_t chunks[] = {1}, blocks[] = {1};
    b2nd_context_t *ctx = b2nd_create_ctx(&storage, 1, shape, chunks, blocks,
                                         op ? "=f8" : "=i8", 0, NULL, 0);
    b2nd_array_t *array = NULL;
    assert(ctx && b2nd_zeros(ctx, &array) == 0);
    b2nd_free_ctx(ctx);
    b2nd_output_t output = B2ND_OUTPUT_INITIALIZER;
    output.kind = B2ND_OUTPUT_ARRAY;
    output.as.array = array;
    bool admitted = false;
    assert(b2nd_schedule_admit(schedule, &input, 1, &output, &admitted, &error) == B2ND_EXEC_SUCCESS);
    assert(admitted);
    b2nd_run_options_t run = B2ND_RUN_OPTIONS_INITIALIZER;
    b2nd_exec_report_t report = B2ND_EXEC_REPORT_INITIALIZER;
    assert(b2nd_execute(schedule, &input, 1, &output, &run, &report, &error) == B2ND_EXEC_SUCCESS);
    assert(report.output_buffer_bytes == 8);
    union {double fp; int64_t integer;} got;
    assert(b2nd_to_cbuffer(array, &got, sizeof(got)) == 0);
    assert((op ? got.fp : (double)got.integer) == expected[op]);
    assert(b2nd_execute(schedule, &stored_input, 1, &output, &run, &report, &error) == B2ND_EXEC_SUCCESS);
    assert(report.decoded_bytes > 0 && report.output_buffer_bytes == 8);
    assert(b2nd_to_cbuffer(array, &got, sizeof(got)) == 0);
    assert((op ? got.fp : (double)got.integer) == expected[op]);
    run.max_output_bytes = 7;
    assert(b2nd_execute(schedule, &input, 1, &output, &run, &report, &error) == B2ND_EXEC_ERR_INVALID_ARG);
    assert(b2nd_to_cbuffer(array, &got, sizeof(got)) == 0);
    assert((op ? got.fp : (double)got.integer) == expected[op]);
    b2nd_free(array);
    b2nd_schedule_free(schedule);
    b2nd_plan_free(plan);
  }
  b2nd_free(input_array);
}

static void strided_storage_output_contract(void) {
  const size_t count = 262147;
  double *values = malloc(count * sizeof(*values));
  double *buffer = malloc(2 * count * sizeof(*buffer));
  assert(values && buffer);
  for (size_t i = 0; i < count; i++) values[i] = (double)i;
  blosc2_storage storage = BLOSC2_STORAGE_DEFAULTS;
  blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
  cp.typesize = 8;
  storage.cparams = &cp;
  int64_t shape[] = {(int64_t)count};
  int32_t chunks[] = {16384}, blocks[] = {4096};
  b2nd_context_t *ctx = b2nd_create_ctx(&storage, 1, shape, chunks, blocks, "=f8", 0, NULL, 0);
  b2nd_array_t *array = NULL;
  assert(ctx && b2nd_from_cbuffer(ctx, &array, values, count * sizeof(*values)) == 0);
  b2nd_free_ctx(ctx);
  b2nd_exec_input_spec_t spec = {"x", B2ND_DTYPE_FLOAT64, 0};
  b2nd_plan_t *plan = NULL;
  b2nd_schedule_t *schedule = NULL;
  b2nd_exec_error_t error = B2ND_EXEC_ERROR_INITIALIZER;
  assert(b2nd_plan_from_expr("x + 1", &spec, 1, NULL, NULL, &plan, &error) == B2ND_EXEC_SUCCESS);
  b2nd_exec_input_meta_t meta = B2ND_EXEC_INPUT_META_INITIALIZER;
  meta.dtype = B2ND_DTYPE_FLOAT64;
  meta.itemsize = 8;
  meta.ndim = 1;
  meta.shape[0] = (int64_t)count;
  b2nd_schedule_options_t sopts = B2ND_SCHEDULE_OPTIONS_INITIALIZER;
  sopts.tile_items = 0;
  assert(b2nd_schedule_create(plan, &meta, 1, &sopts, &schedule, &error) == B2ND_EXEC_SUCCESS);
  b2nd_operand_t input = B2ND_OPERAND_INITIALIZER;
  input.kind = B2ND_OPERAND_ARRAY;
  input.as.array = array;
  b2nd_output_t output = B2ND_OUTPUT_INITIALIZER;
  output.kind = B2ND_OUTPUT_VIEW;
  output.as.view.base = buffer;
  output.as.view.capacity = 2 * count * sizeof(*buffer);
  b2nd_run_options_t run = B2ND_RUN_OPTIONS_INITIALIZER;
  run.workers = 4;
  b2nd_exec_report_t report = B2ND_EXEC_REPORT_INITIALIZER;
  for (int direction = 1; direction >= -1; direction -= 2) {
    for (size_t i = 0; i < 2 * count; i++) buffer[i] = -999;
    output.as.view.offset = direction == 1 ? 0 : (count - 1) * 2 * sizeof(*buffer);
    output.as.view.strides[0] = direction * (int64_t)(2 * sizeof(*buffer));
    bool admitted = false;
    assert(b2nd_schedule_admit(schedule, &input, 1, &output, &admitted, &error) == B2ND_EXEC_SUCCESS);
    assert(admitted);
    assert(b2nd_execute(schedule, &input, 1, &output, &run, &report, &error) == B2ND_EXEC_SUCCESS);
#ifdef _WIN32
    assert(report.tasks == 1);
#else
    assert(report.tasks == 2);
#endif
    assert(report.worker_bytes <= run.max_gather_bytes);
    for (size_t i = 0; i < count; i++) {
      size_t physical = direction == 1 ? i : count - 1 - i;
      assert(buffer[2 * physical] == values[i] + 1);
      assert(buffer[2 * physical + 1] == -999);
    }
  }
  output.as.view.offset = 0;
  output.as.view.strides[0] = 1;
  bool admitted = true;
  assert(b2nd_schedule_admit(schedule, &input, 1, &output, &admitted, &error) == B2ND_EXEC_SUCCESS);
  assert(!admitted);
  assert(b2nd_execute(schedule, &input, 1, &output, &run, &report, &error) == B2ND_EXEC_ERR_INVALID_ARG);
  assert(report.decoded_bytes == 0);
  b2nd_schedule_free(schedule);
  b2nd_plan_free(plan);
  b2nd_free(array);
  free(values);
  free(buffer);
}

int main(void) {
  blosc2_init();
  automatic_schedule_contract();
  compressed_reduction_sink_contract();
  strided_storage_output_contract();
  assert(b2nd_exec_available());

  double x_vals[6] = {0.5, 1.0, 1.5, 2.0, 2.5, 3.0};
  double y_vals[6] = {10.0, 20.0, 30.0, 40.0, 50.0, 60.0};
  blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
  cp.typesize = sizeof(double);
  blosc2_dparams dp = BLOSC2_DPARAMS_DEFAULTS;
  blosc2_storage storage = {.cparams = &cp, .dparams = &dp};
  int64_t shape[1] = {6};
  int32_t chunkshape[1] = {3};
  int32_t blockshape[1] = {2};
  b2nd_context_t *ctx = b2nd_create_ctx(&storage, 1, shape, chunkshape, blockshape,
                                        "<f8", DTYPE_NUMPY_FORMAT, NULL, 0);
  assert(ctx != NULL);
  b2nd_array_t *x = NULL, *y = NULL, *out = NULL;
  assert(b2nd_from_cbuffer(ctx, &x, x_vals, sizeof(x_vals)) == BLOSC2_ERROR_SUCCESS);
  assert(b2nd_from_cbuffer(ctx, &y, y_vals, sizeof(y_vals)) == BLOSC2_ERROR_SUCCESS);
  b2nd_free_ctx(ctx);

  const char *names[2] = {"x", "y"};
  const b2nd_array_t *inputs[2] = {x, y};
  b2nd_exec_error_t err = B2ND_EXEC_ERROR_INITIALIZER;
  assert(b2nd_eval("sin(x) * 2.5 + y", names, inputs, 2,
                   NULL, &out, &err) == B2ND_EXEC_SUCCESS);
  double got[6];
  assert(b2nd_to_cbuffer(out, got, sizeof(got)) == BLOSC2_ERROR_SUCCESS);
  for (int i = 0; i < 6; i++) {
    assert(fabs(got[i] - (sin(x_vals[i]) * 2.5 + y_vals[i])) < 1e-12);
  }
  b2nd_free(out);
  b2nd_free(x);
  b2nd_free(y);

  /* Refcounted plan/schedule lifetime and V1_SIZE contract without miniexpr headers */
  b2nd_exec_input_spec_t spec = {"v", B2ND_DTYPE_FLOAT64, 0};
  b2nd_plan_t *plan = NULL;
  b2nd_exec_options_t eopts = B2ND_EXEC_OPTIONS_INITIALIZER;
  eopts.struct_size = B2ND_EXEC_OPTIONS_V1_SIZE;
  assert(b2nd_plan_from_expr("v * 3.0 + 1.0", &spec, 1, &eopts, NULL, &plan, &err) ==
         B2ND_EXEC_SUCCESS);

  b2nd_exec_input_meta_t meta = B2ND_EXEC_INPUT_META_INITIALIZER;
  meta.dtype = B2ND_DTYPE_FLOAT64;
  meta.itemsize = sizeof(double);
  meta.ndim = 1;
  meta.shape[0] = 6;
  b2nd_schedule_t *sched = NULL;
  assert(b2nd_schedule_create(plan, &meta, 1, NULL, &sched, &err) == B2ND_EXEC_SUCCESS);
  b2nd_plan_free(plan);

  b2nd_operand_t in_op = B2ND_OPERAND_INITIALIZER;
  in_op.kind = B2ND_OPERAND_VIEW;
  in_op.as.view.base = x_vals;
  in_op.as.view.capacity = sizeof(x_vals);
  in_op.as.view.strides[0] = sizeof(double);

  b2nd_output_t out_op = B2ND_OUTPUT_INITIALIZER;
  out_op.kind = B2ND_OUTPUT_VIEW;
  out_op.as.view.base = got;
  out_op.as.view.capacity = sizeof(got);
  out_op.as.view.strides[0] = sizeof(double);

  assert(b2nd_execute(sched, &in_op, 1, &out_op, NULL, NULL, &err) == B2ND_EXEC_SUCCESS);
  for (int i = 0; i < 6; i++) {
    assert(fabs(got[i] - (x_vals[i] * 3.0 + 1.0)) < 1e-12);
  }
  b2nd_schedule_free(sched);
  /* Mean is available through both public expression and graph preparation. */
  int64_t large[6] = {INT64_MAX, INT64_MAX, INT64_MAX, INT64_MAX, INT64_MAX, INT64_MAX};
  spec.dtype = B2ND_DTYPE_INT64;
  meta.dtype = B2ND_DTYPE_INT64;
  in_op.as.view.base = large;
  in_op.as.view.capacity = sizeof(large);
  for (int graph_route = 0; graph_route < 2; graph_route++) {
    if (graph_route) {
      b2nd_exec_node_t nodes[] = {B2ND_EXEC_NODE_INITIALIZER, B2ND_EXEC_NODE_INITIALIZER};
      nodes[0].op = B2ND_OP_INPUT;
      nodes[0].dtype = B2ND_DTYPE_INT64;
      nodes[0].itemsize = 8;
      nodes[1].id = 1;
      nodes[1].op = B2ND_OP_MEAN;
      nodes[1].nargs = 1;
      b2nd_exec_graph_t graph = B2ND_EXEC_GRAPH_INITIALIZER;
      graph.nodes = nodes;
      graph.nnodes = 2;
      graph.ninputs = 1;
      graph.root = 1;
      assert(b2nd_plan_from_graph(&graph, NULL, &plan, &err) == B2ND_EXEC_SUCCESS);
    } else {
      b2nd_reduce_options_t reduce = B2ND_REDUCE_OPTIONS_INITIALIZER;
      reduce.reduction = B2ND_REDUCTION_MEAN;
      b2nd_expr_options_t expr = B2ND_EXPR_OPTIONS_INITIALIZER;
      expr.reduce = &reduce;
      assert(b2nd_plan_from_expr("v", &spec, 1, NULL, &expr, &plan, &err) == B2ND_EXEC_SUCCESS);
    }
    b2nd_plan_info_t info = B2ND_PLAN_INFO_INITIALIZER;
    assert(b2nd_plan_describe(plan, &info) == B2ND_EXEC_SUCCESS);
    assert(info.dtype == B2ND_DTYPE_FLOAT64 && info.reducer == B2ND_REDUCTION_MEAN);
    assert(b2nd_schedule_create(plan, &meta, 1, NULL, &sched, &err) == B2ND_EXEC_SUCCESS);
    double mean = 0;
    out_op.as.view.base = &mean;
    out_op.as.view.capacity = sizeof(mean);
    assert(b2nd_execute(sched, &in_op, 1, &out_op, NULL, NULL, &err) == B2ND_EXEC_SUCCESS);
    assert(mean == (double)INT64_MAX);
    b2nd_schedule_free(sched);
    b2nd_plan_free(plan);
  }
  /* Explicit Boolean accumulators preserve truth, including NaNs. */
  double truth_values[] = {0.0, NAN};
  spec.dtype = B2ND_DTYPE_FLOAT64;
  meta.dtype = B2ND_DTYPE_FLOAT64;
  meta.shape[0] = 2;
  in_op.as.view.base = truth_values;
  in_op.as.view.capacity = sizeof(truth_values);
  for (int product = 0; product < 2; product++) {
    b2nd_reduce_options_t reduce = B2ND_REDUCE_OPTIONS_INITIALIZER;
    reduce.reduction = product ? B2ND_REDUCTION_PROD : B2ND_REDUCTION_SUM;
    reduce.accumulator = B2ND_DTYPE_BOOL;
    b2nd_expr_options_t expr = B2ND_EXPR_OPTIONS_INITIALIZER;
    expr.reduce = &reduce;
    assert(b2nd_plan_from_expr("v", &spec, 1, NULL, &expr, &plan, &err) == B2ND_EXEC_SUCCESS);
    assert(b2nd_schedule_create(plan, &meta, 1, NULL, &sched, &err) == B2ND_EXEC_SUCCESS);
    bool result = true;
    out_op.as.view.base = &result;
    out_op.as.view.capacity = sizeof(result);
    assert(b2nd_execute(sched, &in_op, 1, &out_op, NULL, NULL, &err) == B2ND_EXEC_SUCCESS);
    assert(result == !product);
    b2nd_schedule_free(sched);
    b2nd_plan_free(plan);
  }
  blosc2_destroy();
  return 0;
}
