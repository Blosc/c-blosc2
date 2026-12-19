#undef NDEBUG
#include <b2nd_exec.h>
#include <b2nd_matmul.h>

#include <assert.h>
#include <float.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Zero the entire view before any test selects it as the active union member. */
#define TEST_OPERAND_INITIALIZER {sizeof(b2nd_operand_t), B2ND_OPERAND_ARRAY, {.view = {0}}}
#define TEST_OUTPUT_INITIALIZER {sizeof(b2nd_output_t), B2ND_OUTPUT_ARRAY, {.view = {0}}}

static b2nd_exec_status_t selected_field_read(void *context, const size_t *indices,
                                             size_t count, void *dst, size_t capacity,
                                             b2nd_exec_error_t *error) {
  (void)error;
  return b2nd_field_reader_read(context, indices, count, dst, capacity) < 0
      ? B2ND_EXEC_ERR_EVAL : B2ND_EXEC_SUCCESS;
}

static void selected_mask_mean_contract(void) {
  double values[] = {300, NAN, 1, INFINITY};
  uint8_t mask[] = {1, 0, 1, 0};
  const void *buffers[] = {values, mask};
  const char *dtypes[] = {"=f8", "|b1"};
  b2nd_exec_dtype_t types[] = {B2ND_DTYPE_FLOAT64, B2ND_DTYPE_BOOL};
  b2nd_exec_node_t nodes[] = {B2ND_EXEC_NODE_INITIALIZER, B2ND_EXEC_NODE_INITIALIZER,
                             B2ND_EXEC_NODE_INITIALIZER};
  b2nd_exec_input_meta_t meta[] = {B2ND_EXEC_INPUT_META_INITIALIZER, B2ND_EXEC_INPUT_META_INITIALIZER};
  b2nd_operand_t inputs[] = {TEST_OPERAND_INITIALIZER, TEST_OPERAND_INITIALIZER};
  b2nd_array_t *arrays[2];
  b2nd_field_reader_t *readers[2];
  int64_t shape[] = {4}, start[] = {3}, step[] = {-1}, length[] = {4};
  for (size_t i = 0; i < 2; ++i) {
    size_t width = i ? 1 : 8;
    nodes[i].id = (uint32_t)i;
    nodes[i].slot = (uint32_t)i;
    nodes[i].op = B2ND_OP_INPUT;
    nodes[i].dtype = types[i];
    nodes[i].itemsize = width;
    meta[i].dtype = types[i];
    meta[i].itemsize = width;
    meta[i].ndim = 1;
    meta[i].shape[0] = 4;
    int32_t chunks[] = {i ? 2 : 3}, blocks[] = {i ? 1 : 2};
    blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
    cp.typesize = (int32_t)width;
    blosc2_storage storage = {.cparams = &cp};
    b2nd_context_t *ctx = b2nd_create_ctx(&storage, 1, shape, chunks, blocks, dtypes[i], 0, NULL, 0);
    assert(ctx && b2nd_from_cbuffer(ctx, &arrays[i], buffers[i], 4*width) == 0);
    b2nd_free_ctx(ctx);
    assert(b2nd_field_reader_open(arrays[i], 0, width, 1024, &readers[i]) == 0);
    assert(b2nd_field_reader_select(readers[i], start, step, length) == 0);
    inputs[i].kind = B2ND_OPERAND_SOURCE;
    inputs[i].as.source = (b2nd_source_t){.dtype=types[i], .itemsize=width, .ndim=1,
        .shape={4}, .context=readers[i], .read=selected_field_read};
  }
  nodes[2].id = 2;
  nodes[2].op = B2ND_OP_MEAN;
  nodes[2].dtype = B2ND_DTYPE_INT8;
  nodes[2].itemsize = 1;
  nodes[2].nargs = 1;
  nodes[2].has_where = true;
  nodes[2].where = 1;
  b2nd_exec_graph_t graph = B2ND_EXEC_GRAPH_INITIALIZER;
  graph.nodes = nodes;
  graph.nnodes = 3;
  graph.ninputs = 2;
  graph.root = 2;
  b2nd_exec_op_t operations[] = {B2ND_OP_MEAN, B2ND_OP_VAR, B2ND_OP_STD};
  double expected[] = {-64, 22350.25, 149.5};
  for (size_t op = 0; op < 3; ++op) {
    nodes[2].op = operations[op];
    nodes[2].dtype = op ? B2ND_DTYPE_FLOAT64 : B2ND_DTYPE_INT8;
    nodes[2].itemsize = op ? 8 : 1;
    b2nd_plan_t *plan = NULL;
    b2nd_schedule_t *schedule = NULL;
    b2nd_exec_error_t error = B2ND_EXEC_ERROR_INITIALIZER;
    assert(b2nd_plan_from_graph(&graph, NULL, &plan, &error) == 0);
    assert(b2nd_schedule_create(plan, meta, 2, NULL, &schedule, &error) == 0);
    double actual = 0;
    b2nd_output_t output = TEST_OUTPUT_INITIALIZER;
    output.kind = B2ND_OUTPUT_VIEW;
    output.as.view.base = &actual;
    output.as.view.capacity = sizeof(actual);
    b2nd_exec_report_t report = B2ND_EXEC_REPORT_INITIALIZER;
    assert(b2nd_execute(schedule, inputs, 2, &output, NULL, &report, &error) == 0);
    assert(actual == expected[op] && report.cast_flags == (op ? 0 : B2ND_FP_INVALID));
    assert(report.read_calls == 2 && report.read_items == 6 && report.max_read_items == 4);
    b2nd_schedule_free(schedule);
    b2nd_plan_free(plan);
  }
  for (size_t i = 0; i < 2; ++i) { b2nd_field_reader_free(readers[i]); b2nd_free(arrays[i]); }
}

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
  b2nd_operand_t input = TEST_OPERAND_INITIALIZER;
  input.kind = B2ND_OPERAND_VIEW;
  input.as.view.base = values;
  input.as.view.capacity = count * sizeof(*values);
  input.as.view.strides[0] = sizeof(*values);
  int64_t result = 0;
  b2nd_output_t output = TEST_OUTPUT_INITIALIZER;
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
  b2nd_operand_t input = TEST_OPERAND_INITIALIZER;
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
  b2nd_operand_t stored_input = TEST_OPERAND_INITIALIZER;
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
    b2nd_output_t output = TEST_OUTPUT_INITIALIZER;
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
  /* The two physical blocks of each three-item chunk include an edge pad. */
  b2nd_plan_t *map = NULL;
  b2nd_schedule_t *grid = NULL;
  assert(b2nd_plan_from_expr("x + x", &spec, 1, NULL, NULL, &map, &error) == 0);
  assert(b2nd_schedule_create(map, &meta, 1, NULL, &grid, &error) == 0);
  input_ctx = b2nd_create_ctx(&input_storage, 1, input_shape, input_chunks, input_blocks, "=i4", 0, NULL, 0);
  b2nd_array_t *target;
  assert(input_ctx && b2nd_from_cbuffer(input_ctx, &target, values, sizeof(values)) == 0);
  b2nd_free_ctx(input_ctx);
  b2nd_output_t output = TEST_OUTPUT_INITIALIZER;
  output.as.array = target;
  b2nd_run_options_t run = B2ND_RUN_OPTIONS_INITIALIZER;
  uint8_t candidates[4] = {0, 1, 0, 0};
  run.candidate_blocks = candidates;
  run.candidate_count = 3;
  b2nd_exec_report_t report = B2ND_EXEC_REPORT_INITIALIZER;
  int32_t result[4];
  assert(b2nd_execute(grid, &stored_input, 1, &output, &run, &report, &error) == B2ND_EXEC_ERR_INVALID_ARG);
  assert(b2nd_to_cbuffer(target, result, sizeof(result)) == 0 && !memcmp(values, result, sizeof(result)));
  run.candidate_count = 4;
  for (int skip = 1; skip >= 0; --skip) {
    run.prune_chunks = skip;
    assert(b2nd_execute(grid, &stored_input, 1, &output, &run, &report, &error) == 0);
    assert(report.tiles == 1 && report.decodes == 1);
    assert(b2nd_to_cbuffer(target, result, sizeof(result)) == 0);
    assert(!result[0] && !result[1] && result[2] == 6 && result[3] == (skip ? 4 : 0));
  }
  b2nd_schedule_free(grid);
  b2nd_plan_free(map);
  b2nd_free(target);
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
  b2nd_operand_t input = TEST_OPERAND_INITIALIZER;
  input.kind = B2ND_OPERAND_ARRAY;
  input.as.array = array;
  b2nd_output_t output = TEST_OUTPUT_INITIALIZER;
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

static size_t scan_test_index(const int64_t *shape, int axis, size_t group, size_t position) {
  size_t coordinates[3] = {0};
  for (int d = 2; d >= 0; d--) {
    if (d == axis) coordinates[d] = position;
    else {
      coordinates[d] = group % (size_t)shape[d];
      group /= (size_t)shape[d];
    }
  }
  return (coordinates[0] * (size_t)shape[1] + coordinates[1]) * (size_t)shape[2] + coordinates[2];
}

static void check_scans(void) {
  int64_t shape[] = {2, 5, 3};
  int32_t chunks[] = {1, 3, 2}, blocks[] = {1, 2, 1};
  for (int kind = 0; kind < 5; kind++) {
    b2nd_exec_dtype_t source_dtype = kind == 1 ? B2ND_DTYPE_FLOAT32 :
        kind == 2 ? B2ND_DTYPE_FLOAT64 : kind == 4 ? B2ND_DTYPE_BOOL : B2ND_DTYPE_INT16;
    b2nd_exec_dtype_t target_dtype = kind == 3 ? B2ND_DTYPE_INT64 : source_dtype;
    size_t input_width = kind == 1 ? 4 : kind == 2 ? 8 : kind == 4 ? 1 : 2;
    size_t width = kind == 3 ? 8 : input_width;
    unsigned char values[30 * 8] = {0};
    const char *dtype = kind == 1 ? "=f4" : kind == 2 ? "=f8" : kind == 4 ? "|b1" : "=i2";
    for (size_t i = 0; i < 30; i++) {
      if (kind == 1) {
        float value = i % 3 == 0 ? 1e8f : i % 3 == 1 ? -1e8f : 3.0f;
        memcpy(values + i * input_width, &value, input_width);
      } else if (kind == 2) {
        double value = i % 3 == 0 ? 1e16 : i % 3 == 1 ? -1e16 : 3.0;
        memcpy(values + i * input_width, &value, input_width);
      } else if (kind == 4) {
        values[i] = i % 3 != 0;
      } else {
        int16_t value = i % 3 == 0 ? 20000 : i % 3 == 1 ? 1 : 30000;
        memcpy(values + i * input_width, &value, input_width);
      }
    }
    blosc2_storage storage = BLOSC2_STORAGE_DEFAULTS;
    blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
    cp.typesize = (int32_t)input_width;
    cp.nthreads = 1;
    storage.cparams = &cp;
    b2nd_context_t *ctx = b2nd_create_ctx(&storage, 3, shape, chunks, blocks, dtype, 0, NULL, 0);
    b2nd_array_t *array = NULL;
    assert(ctx && b2nd_from_cbuffer(ctx, &array, values, (int64_t)(30 * input_width)) == 0);
    b2nd_free_ctx(ctx);
    for (int product = 0; product < 2; product++) {
      for (int axis = 0; axis < 3; axis++) {
        for (int initial = 0; initial < 2; initial++) {
          int64_t out_shape[3] = {shape[0], shape[1], shape[2]};
          out_shape[axis] += initial;
          size_t items = (size_t)(out_shape[0] * out_shape[1] * out_shape[2]);
          unsigned char expected[60 * 8] = {0};
          size_t groups = 30 / (size_t)shape[axis];
          for (size_t group = 0; group < groups; group++) {
            uint64_t integer = product ? 1 : 0;
            float f32 = product ? 1.0f : 0.0f;
            double f64 = product ? 1.0 : 0.0;
            for (size_t pos = 0; pos < (size_t)out_shape[axis]; pos++) {
              if (pos >= (size_t)initial) {
                size_t input_index = scan_test_index(shape, axis, group, pos - (size_t)initial);
                if (kind == 1) {
                  float value;
                  memcpy(&value, values + input_index * input_width, input_width);
                  f32 = product ? f32 * value : f32 + value;
                } else if (kind == 2) {
                  double value;
                  memcpy(&value, values + input_index * input_width, input_width);
                  f64 = product ? f64 * value : f64 + value;
                } else if (kind == 4) {
                  integer = product ? (integer && values[input_index]) : (integer || values[input_index]);
                } else {
                  int16_t source;
                  memcpy(&source, values + input_index * input_width, input_width);
                  uint16_t mapped = (uint16_t)((uint64_t)(uint16_t)source * 2);
                  int16_t signed_mapped;
                  memcpy(&signed_mapped, &mapped, sizeof(mapped));
                  uint64_t value = kind == 3 ? (uint64_t)(int64_t)signed_mapped : mapped;
                  integer = product ? integer * value : integer + value;
                  if (kind == 0) integer = (uint16_t)integer;
                }
              }
              size_t index = scan_test_index(out_shape, axis, group, pos);
              if (kind == 1) memcpy(expected + index * width, &f32, width);
              else if (kind == 2) memcpy(expected + index * width, &f64, width);
              else if (kind == 0) {
                uint16_t value = (uint16_t)integer;
                memcpy(expected + index * width, &value, width);
              } else if (kind == 4) expected[index] = (uint8_t)integer;
              else memcpy(expected + index * width, &integer, width);
            }
          }
          for (int graph_route = 0; graph_route < 2; graph_route++) {
            b2nd_plan_t *plan = NULL;
            b2nd_exec_error_t error = B2ND_EXEC_ERROR_INITIALIZER;
            b2nd_exec_op_t op = product ? B2ND_OP_CUMULATIVE_PROD : B2ND_OP_CUMULATIVE_SUM;
            bool mapped = kind == 0 || kind == 3;
            if (graph_route) {
              b2nd_exec_node_t nodes[] = {B2ND_EXEC_NODE_INITIALIZER,
                  B2ND_EXEC_NODE_INITIALIZER, B2ND_EXEC_NODE_INITIALIZER};
              nodes[0].op = B2ND_OP_INPUT;
              nodes[0].dtype = source_dtype;
              nodes[0].itemsize = input_width;
              nodes[1].id = 1;
              nodes[1].op = B2ND_OP_ADD;
              nodes[1].nargs = 2;
              nodes[2].id = 2;
              nodes[2].op = op;
              nodes[2].nargs = 1;
              nodes[2].args[0] = mapped ? 1 : 0;
              nodes[2].dtype = kind == 3 ? B2ND_DTYPE_AUTO : target_dtype;
              nodes[2].itemsize = kind == 3 ? 0 : width;
              nodes[2].has_axes = true;
              nodes[2].naxes = 1;
              nodes[2].axes[0] = axis;
              nodes[2].include_initial = initial != 0;
              b2nd_exec_graph_t graph = B2ND_EXEC_GRAPH_INITIALIZER;
              graph.nodes = nodes;
              graph.nnodes = 3;
              graph.ninputs = 1;
              graph.root = 2;
              /* Avoid an unused map node in identity graphs. */
              if (!mapped) {
                nodes[1] = nodes[2];
                nodes[1].id = 1;
                graph.nnodes = 2;
                graph.root = 1;
              }
              assert(b2nd_plan_from_graph(&graph, NULL, &plan, &error) == B2ND_EXEC_SUCCESS);
            } else {
              b2nd_exec_input_spec_t spec = {"x", source_dtype, input_width};
              b2nd_reduce_options_t reduce = B2ND_REDUCE_OPTIONS_INITIALIZER;
              reduce.reduction = product ? B2ND_REDUCTION_CUMULATIVE_PROD : B2ND_REDUCTION_CUMULATIVE_SUM;
              reduce.has_axes = true;
              reduce.naxes = 1;
              reduce.axes[0] = axis;
              reduce.include_initial = initial != 0;
              reduce.accumulator = kind == 3 ? B2ND_DTYPE_AUTO : target_dtype;
              b2nd_expr_options_t expr = B2ND_EXPR_OPTIONS_INITIALIZER;
              expr.reduce = &reduce;
              assert(b2nd_plan_from_expr(mapped ? "x + x" : "x", &spec, 1, NULL, &expr,
                                           &plan, &error) == B2ND_EXEC_SUCCESS);
            }
            b2nd_plan_info_t pinfo = B2ND_PLAN_INFO_INITIALIZER;
            assert(b2nd_plan_describe(plan, &pinfo) == B2ND_EXEC_SUCCESS);
            assert(pinfo.dtype == target_dtype && pinfo.map_dtype == target_dtype);
            assert(pinfo.include_initial == (initial != 0));
            b2nd_exec_input_meta_t meta = B2ND_EXEC_INPUT_META_INITIALIZER;
            meta.dtype = source_dtype;
            meta.itemsize = input_width;
            meta.ndim = 3;
            memcpy(meta.shape, shape, sizeof(shape));
            b2nd_schedule_options_t sopts = B2ND_SCHEDULE_OPTIONS_INITIALIZER;
            sopts.tile_items = 2;
            b2nd_schedule_t *schedule = NULL;
            assert(b2nd_schedule_create(plan, &meta, 1, &sopts, &schedule, &error) == B2ND_EXEC_SUCCESS);
            b2nd_schedule_info_t info = B2ND_SCHEDULE_INFO_INITIALIZER;
            assert(b2nd_schedule_describe(schedule, &info) == B2ND_EXEC_SUCCESS);
            assert(info.output_ndim == 3 && info.output_items == items);
            assert(memcmp(info.output_shape, out_shape, sizeof(out_shape)) == 0);
            for (int stored = 0; stored < 2; stored++) {
              b2nd_operand_t input = TEST_OPERAND_INITIALIZER;
              input.kind = stored ? B2ND_OPERAND_ARRAY : B2ND_OPERAND_VIEW;
              if (stored) input.as.array = array;
              else {
                input.as.view.base = values;
                input.as.view.capacity = 30 * input_width;
                input.as.view.strides[2] = (int64_t)input_width;
                input.as.view.strides[1] = (int64_t)(3 * input_width);
                input.as.view.strides[0] = (int64_t)(15 * input_width);
              }
              for (int negative = 0; negative < 2; negative++) {
                unsigned char actual[120 * 8];
                memset(actual, 0xa7, sizeof(actual));
                b2nd_output_t output = TEST_OUTPUT_INITIALIZER;
                output.kind = B2ND_OUTPUT_VIEW;
                output.as.view.base = actual;
                output.as.view.capacity = items * width * 2;
                output.as.view.offset = negative ? (items * 2 - 1) * width : width;
                int64_t stride = negative ? -(int64_t)(width * 2) : (int64_t)(width * 2);
                for (int d = 2; d >= 0; d--) {
                  output.as.view.strides[d] = stride;
                  stride *= out_shape[d];
                }
                b2nd_run_options_t run = B2ND_RUN_OPTIONS_INITIALIZER;
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
                run.workers = 4;
#endif
                b2nd_exec_report_t report = B2ND_EXEC_REPORT_INITIALIZER;
                b2nd_exec_status_t status = b2nd_execute(schedule, &input, 1, &output, &run, &report, &error);
                if (status != B2ND_EXEC_SUCCESS) {
                  fprintf(stderr, "scan kind=%d product=%d axis=%d initial=%d graph=%d stored=%d negative=%d: %s\n",
                          kind, product, axis, initial, graph_route, stored, negative, error.message);
                }
                assert(status == B2ND_EXEC_SUCCESS);
                for (size_t i = 0; i < items; i++) {
                  size_t slot = negative ? 2 * (items - 1 - i) + 1 : 2 * i + 1;
                  assert(memcmp(actual + slot * width, expected + i * width, width) == 0);
                  for (size_t byte = 0; byte < width; byte++) assert(actual[2 * i * width + byte] == 0xa7);
                }
                assert(report.mapped_bytes <= 2 * (width + input_width) + 8);
              }
            }
            b2nd_schedule_free(schedule);
            b2nd_plan_free(plan);
          }
        }
      }
    }
    b2nd_free(array);
  }
}

static void check_empty_and_single_scan_group(void) {
  const double values[] = {-0.0, -0.0, 1e16, -1e16, 3.0, 0.5, 1.0};
  for (size_t count = 0; count <= 7; count += 7) {
    for (int initial = 0; initial < 2; initial++) {
      for (int product = 0; product < 2; product++) {
        b2nd_exec_input_spec_t spec = {"x", B2ND_DTYPE_FLOAT64, 8};
        b2nd_reduce_options_t reduce = B2ND_REDUCE_OPTIONS_INITIALIZER;
        reduce.reduction = product ? B2ND_REDUCTION_CUMULATIVE_PROD : B2ND_REDUCTION_CUMULATIVE_SUM;
        reduce.include_initial = initial != 0;
        b2nd_expr_options_t expr = B2ND_EXPR_OPTIONS_INITIALIZER;
        expr.reduce = &reduce;
        b2nd_plan_t *plan = NULL;
        b2nd_exec_error_t error = B2ND_EXEC_ERROR_INITIALIZER;
        assert(b2nd_plan_from_expr("x", &spec, 1, NULL, &expr, &plan, &error) == B2ND_EXEC_SUCCESS);
        b2nd_exec_input_meta_t meta = B2ND_EXEC_INPUT_META_INITIALIZER;
        meta.dtype = B2ND_DTYPE_FLOAT64;
        meta.itemsize = 8;
        meta.ndim = 1;
        meta.shape[0] = (int64_t)count;
        b2nd_schedule_options_t sopts = B2ND_SCHEDULE_OPTIONS_INITIALIZER;
        sopts.tile_items = 2;
        b2nd_schedule_t *schedule = NULL;
        assert(b2nd_schedule_create(plan, &meta, 1, &sopts, &schedule, &error) == B2ND_EXEC_SUCCESS);
        b2nd_operand_t input = TEST_OPERAND_INITIALIZER;
        input.kind = B2ND_OPERAND_VIEW;
        input.as.view.base = values;
        input.as.view.capacity = count * sizeof(double);
        input.as.view.strides[0] = sizeof(double);
        double actual[8], expected[8], state = product ? 1.0 : 0.0;
        for (size_t i = 0; i < 8; i++) actual[i] = -999.0;
        for (size_t i = 0; i < count + (size_t)initial; i++) {
          if (i == (size_t)initial) state = values[0];
          else if (i > (size_t)initial) {
            state = product ? state * values[i - (size_t)initial] : state + values[i - (size_t)initial];
          }
          expected[i] = state;
        }
        b2nd_output_t output = TEST_OUTPUT_INITIALIZER;
        output.kind = B2ND_OUTPUT_VIEW;
        output.as.view.base = actual;
        output.as.view.capacity = (count + (size_t)initial) * sizeof(double);
        output.as.view.strides[0] = sizeof(double);
        b2nd_run_options_t run = B2ND_RUN_OPTIONS_INITIALIZER;
        run.workers = 4;
        b2nd_exec_report_t report = B2ND_EXEC_REPORT_INITIALIZER;
        assert(b2nd_execute(schedule, &input, 1, &output, &run, &report, &error) == B2ND_EXEC_SUCCESS);
        assert(report.tasks == 1);
        assert(memcmp(actual, expected, output.as.view.capacity) == 0);
        if (!count && !initial) assert(actual[0] == -999.0);
        b2nd_schedule_free(schedule);
        b2nd_plan_free(plan);
      }
    }
  }
}

static void check_flattened_scans(void) {
  const double values[] = {1, 2, 3, 4, 5, 6};
  int64_t shape[] = {2, 3};
  int32_t chunks[] = {1, 2}, blocks[] = {1, 1};
  for (int rank = 0; rank <= 2; rank += 2) {
    size_t count = rank ? 6 : 1;
    blosc2_storage storage = BLOSC2_STORAGE_DEFAULTS;
    blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
    cp.typesize = 8;
    cp.nthreads = 1;
    storage.cparams = &cp;
    b2nd_context_t *ctx = b2nd_create_ctx(&storage, (int8_t)rank, shape, chunks, blocks, "=f8", 0, NULL, 0);
    b2nd_array_t *array = NULL;
    assert(ctx && b2nd_from_cbuffer(ctx, &array, values, (int64_t)(count * 8)) == 0);
    b2nd_free_ctx(ctx);
    for (int product = 0; product < 2; product++) {
      for (int initial = 0; initial < 2; initial++) {
        b2nd_exec_input_spec_t spec = {"x", B2ND_DTYPE_FLOAT64, 8};
        b2nd_reduce_options_t reduce = B2ND_REDUCE_OPTIONS_INITIALIZER;
        reduce.reduction = product ? B2ND_REDUCTION_CUMULATIVE_PROD : B2ND_REDUCTION_CUMULATIVE_SUM;
        reduce.include_initial = initial != 0;
        b2nd_expr_options_t expr = B2ND_EXPR_OPTIONS_INITIALIZER;
        expr.reduce = &reduce;
        b2nd_plan_t *plan = NULL;
        b2nd_exec_error_t error = B2ND_EXEC_ERROR_INITIALIZER;
        assert(b2nd_plan_from_expr("x", &spec, 1, NULL, &expr, &plan, &error) == B2ND_EXEC_SUCCESS);
        b2nd_exec_input_meta_t meta = B2ND_EXEC_INPUT_META_INITIALIZER;
        meta.dtype = B2ND_DTYPE_FLOAT64;
        meta.itemsize = 8;
        meta.ndim = (size_t)rank;
        memcpy(meta.shape, shape, (size_t)rank * sizeof(int64_t));
        b2nd_schedule_t *schedule = NULL;
        assert(b2nd_schedule_create(plan, &meta, 1, NULL, &schedule, &error) == B2ND_EXEC_SUCCESS);
        b2nd_schedule_info_t info = B2ND_SCHEDULE_INFO_INITIALIZER;
        assert(b2nd_schedule_describe(schedule, &info) == B2ND_EXEC_SUCCESS);
        assert(info.output_ndim == 1 && info.output_shape[0] == (int64_t)(count + (size_t)initial));
        for (int stored = 0; stored < 2; stored++) {
          b2nd_operand_t input = TEST_OPERAND_INITIALIZER;
          input.kind = stored ? B2ND_OPERAND_ARRAY : B2ND_OPERAND_VIEW;
          if (stored) input.as.array = array;
          else {
            input.as.view.base = values;
            input.as.view.capacity = count * sizeof(double);
            input.as.view.strides[0] = 3 * sizeof(double);
            input.as.view.strides[1] = sizeof(double);
          }
          double actual[8], expected[8], state = product ? 1 : 0;
          for (size_t i = 0; i < count + (size_t)initial; i++) {
            if (i == (size_t)initial) state = values[0];
            else if (i > (size_t)initial) state = product ? state * values[i - (size_t)initial] : state + values[i - (size_t)initial];
            expected[i] = state;
          }
          b2nd_output_t output = TEST_OUTPUT_INITIALIZER;
          output.kind = B2ND_OUTPUT_VIEW;
          output.as.view.base = actual;
          output.as.view.capacity = (count + (size_t)initial) * sizeof(double);
          output.as.view.strides[0] = sizeof(double);
          assert(b2nd_execute(schedule, &input, 1, &output, NULL, NULL, &error) == B2ND_EXEC_SUCCESS);
          assert(memcmp(actual, expected, output.as.view.capacity) == 0);
        }
        b2nd_schedule_free(schedule);
        b2nd_plan_free(plan);
      }
    }
    b2nd_free(array);
  }
}

static int forbidden_destination_postfilter(blosc2_postfilter_params *params) {
  (void)params;
  assert(!"Native output admission invoked a destination postfilter");
  return -1;
}

static void check_streamed_reduction_outputs(void) {
  const b2nd_reduction_kind_t operations[] = {B2ND_REDUCTION_SUM, B2ND_REDUCTION_VAR,
      B2ND_REDUCTION_ARGMAX, B2ND_REDUCTION_ALL,
      B2ND_REDUCTION_CUMULATIVE_SUM, B2ND_REDUCTION_CUMULATIVE_PROD};
  for (size_t op = 0; op < sizeof(operations) / sizeof(operations[0]); op++) {
    bool scan = op >= 4, truth = op == 3, moments = op == 1;
    int16_t values[257 * 3];
    size_t input_items = scan ? 257 : 257 * 3;
    for (size_t i = 0; i < input_items; i++) {
      values[i] = scan ? (int16_t)(i % 3 + 1) : (int16_t)(i / 3 % 5 + i % 3 + 1);
    }
    int64_t shape[] = {257, 3};
    int32_t chunks[] = {19, 2}, blocks[] = {5, 1};
    blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
    cp.typesize = 2;
    cp.nthreads = 1;
    blosc2_storage storage = BLOSC2_STORAGE_DEFAULTS;
    storage.cparams = &cp;
    b2nd_context_t *ctx = b2nd_create_ctx(&storage, scan ? 1 : 2, shape, chunks, blocks, "=i2", 0, NULL, 0);
    b2nd_array_t *array = NULL;
    assert(ctx && b2nd_from_cbuffer(ctx, &array, values, (int64_t)(input_items * 2)) == 0);
    b2nd_free_ctx(ctx);
    for (int initial = 0; initial <= (scan ? 1 : 0); initial++) {
      b2nd_exec_input_spec_t spec = {"x", B2ND_DTYPE_INT16, 2};
      b2nd_reduce_options_t reduce = B2ND_REDUCE_OPTIONS_INITIALIZER;
      reduce.reduction = operations[op];
      reduce.has_axes = !scan;
      reduce.naxes = scan ? 0 : 1;
      reduce.axes[0] = 1;
      reduce.include_initial = initial != 0;
      b2nd_expr_options_t expr = B2ND_EXPR_OPTIONS_INITIALIZER;
      expr.reduce = &reduce;
      b2nd_plan_t *plan = NULL;
      b2nd_exec_error_t error = B2ND_EXEC_ERROR_INITIALIZER;
      assert(b2nd_plan_from_expr("x + x", &spec, 1, NULL, &expr, &plan, &error) == B2ND_EXEC_SUCCESS);
      b2nd_exec_input_meta_t meta = B2ND_EXEC_INPUT_META_INITIALIZER;
      meta.dtype = B2ND_DTYPE_INT16;
      meta.itemsize = 2;
      meta.ndim = scan ? 1 : 2;
      memcpy(meta.shape, shape, meta.ndim * sizeof(int64_t));
      b2nd_schedule_t *schedule = NULL;
      assert(b2nd_schedule_create(plan, &meta, 1, NULL, &schedule, &error) == B2ND_EXEC_SUCCESS);
      for (int stored = 0; stored < 2; stored++) {
        for (int persistent = 0; persistent < 2; persistent++) {
          b2nd_operand_t input = TEST_OPERAND_INITIALIZER;
          input.kind = stored ? B2ND_OPERAND_ARRAY : B2ND_OPERAND_VIEW;
          if (stored) input.as.array = array;
          else {
            input.as.view.base = values;
            input.as.view.capacity = input_items * 2;
            input.as.view.strides[0] = scan ? 2 : 6;
            input.as.view.strides[1] = 2;
          }
          int64_t output_shape[] = {257 + initial};
          int32_t output_chunks[] = {17}, output_blocks[] = {5};
          size_t width = truth ? 1 : 8;
          blosc2_cparams out_cp = BLOSC2_CPARAMS_DEFAULTS;
          out_cp.typesize = (int32_t)width;
#ifdef __EMSCRIPTEN__
          out_cp.nthreads = 1;
#else
          out_cp.nthreads = 3;
#endif
          blosc2_storage out_storage = BLOSC2_STORAGE_DEFAULTS;
          out_storage.cparams = &out_cp;
          const char *path = "public-exec-streamed-output.b2nd";
          if (persistent) {
            blosc2_remove_urlpath(path);
            out_storage.urlpath = (char *)path;
            out_storage.contiguous = true;
          }
          const char *dtype = truth ? "|b1" : moments ? "=f8" : "=i8";
          ctx = b2nd_create_ctx(&out_storage, 1, output_shape, output_chunks, output_blocks, dtype, 0, NULL, 0);
          b2nd_array_t *target = NULL;
          assert(ctx && b2nd_zeros(ctx, &target) == 0);
          b2nd_free_ctx(ctx);
          b2nd_output_t output = TEST_OUTPUT_INITIALIZER;
          output.kind = B2ND_OUTPUT_ARRAY;
          output.as.array = target;
          b2nd_run_options_t run = B2ND_RUN_OPTIONS_INITIALIZER;
          run.workers = 4;
          size_t workspace = 2 * (size_t)target->extchunknitems * width + BLOSC2_MAX_OVERHEAD;
          run.max_output_bytes = workspace - 1;
          b2nd_exec_report_t report = B2ND_EXEC_REPORT_INITIALIZER;
          assert(b2nd_execute(schedule, &input, 1, &output, &run, &report, &error) != B2ND_EXEC_SUCCESS);
          assert(report.tasks == 0 && report.decodes == 0 && report.write_items == 0);
          uint64_t untouched[258] = {0}, actual[258] = {0};
          assert(b2nd_to_cbuffer(target, actual, output_shape[0] * (int64_t)width) == 0);
          assert(!memcmp(actual, untouched, (size_t)output_shape[0] * width));
          run.max_output_bytes = workspace;
          blosc2_context *original_cctx = target->sc->cctx;
          b2nd_exec_status_t status = b2nd_execute(schedule, &input, 1, &output, &run, &report, &error);
          if (status != B2ND_EXEC_SUCCESS) fprintf(stderr, "streamed op=%zu initial=%d stored=%d persistent=%d: %s\n",
              op, initial, stored, persistent, error.message);
          assert(status == B2ND_EXEC_SUCCESS);
          assert(report.tasks == 1 && report.output_buffer_bytes == workspace);
          blosc2_cparams unchanged;
          assert(target->sc->cctx == original_cctx &&
              blosc2_ctx_get_cparams(target->sc->cctx, &unchanged) == 0 && unchanged.nthreads == out_cp.nthreads);
          assert(report.write_items == (size_t)output_shape[0] && report.written_bytes == (size_t)output_shape[0] * width);
          assert(b2nd_to_cbuffer(target, actual, output_shape[0] * (int64_t)width) == 0);
          uint64_t prefix = op == 5 ? 1 : 0;
          for (size_t i = 0; i < (size_t)output_shape[0]; i++) {
            uint64_t expected;
            if (scan) {
              if (i >= (size_t)initial) {
                uint64_t value = (uint64_t)(2 * values[i - (size_t)initial]);
                prefix = op == 5 ? prefix * value : prefix + value;
              }
              expected = prefix;
            } else expected = op == 0 ? 6 * (i % 5 + 2) : op == 2 ? 2 : 1;
            if (truth) assert(((uint8_t *)actual)[i] == 1);
            else if (moments) assert(fabs(((double *)actual)[i] - 8.0 / 3.0) < 1e-12);
            else assert(actual[i] == expected);
          }
          if (op == 0 && !stored && !persistent) {
            blosc2_context *original = target->sc->dctx;
            blosc2_dparams dp = BLOSC2_DPARAMS_DEFAULTS;
            dp.nthreads = 1;
            dp.schunk = target->sc;
            blosc2_postfilter_params postparams = {0};
            dp.postparams = &postparams;
            dp.postfilter = forbidden_destination_postfilter;
            target->sc->dctx = blosc2_create_dctx(dp);
            assert(target->sc->dctx);
            bool admitted = true;
            assert(b2nd_schedule_admit(schedule, &input, 1, &output, &admitted, &error) == B2ND_EXEC_SUCCESS);
            assert(!admitted);
            assert(b2nd_execute(schedule, &input, 1, &output, &run, &report, &error) == B2ND_EXEC_ERR_UNSUPPORTED);
            assert(report.tasks == 0 && report.write_items == 0);
            blosc2_free_ctx(target->sc->dctx);
            target->sc->dctx = original;
          }
          b2nd_free(target);
          if (persistent) blosc2_remove_urlpath(path);
        }
      }
      b2nd_schedule_free(schedule);
      b2nd_plan_free(plan);
    }
    if (op == 4) {
      b2nd_exec_input_spec_t spec = {"x", B2ND_DTYPE_INT16, 2};
      b2nd_reduce_options_t reduce = B2ND_REDUCE_OPTIONS_INITIALIZER;
      reduce.reduction = B2ND_REDUCTION_CUMULATIVE_SUM;
      reduce.accumulator = B2ND_DTYPE_INT16;
      b2nd_expr_options_t expr = B2ND_EXPR_OPTIONS_INITIALIZER;
      expr.reduce = &reduce;
      b2nd_plan_t *plan = NULL;
      b2nd_exec_error_t error = B2ND_EXEC_ERROR_INITIALIZER;
      assert(b2nd_plan_from_expr("x + x", &spec, 1, NULL, &expr, &plan, &error) == B2ND_EXEC_SUCCESS);
      b2nd_exec_input_meta_t meta = B2ND_EXEC_INPUT_META_INITIALIZER;
      meta.dtype = B2ND_DTYPE_INT16;
      meta.itemsize = 2;
      meta.ndim = 1;
      meta.shape[0] = 257;
      b2nd_schedule_t *schedule = NULL;
      assert(b2nd_schedule_create(plan, &meta, 1, NULL, &schedule, &error) == B2ND_EXEC_SUCCESS);
      b2nd_operand_t input = TEST_OPERAND_INITIALIZER;
      input.kind = B2ND_OPERAND_ARRAY;
      input.as.array = array;
      b2nd_output_t output = TEST_OUTPUT_INITIALIZER;
      output.kind = B2ND_OUTPUT_ARRAY;
      output.as.array = array;
      b2nd_run_options_t run = B2ND_RUN_OPTIONS_INITIALIZER;
      run.max_output_bytes = 2 * (size_t)array->extchunknitems * 2 + BLOSC2_MAX_OVERHEAD;
      b2nd_exec_report_t report = B2ND_EXEC_REPORT_INITIALIZER;
      assert(b2nd_execute(schedule, &input, 1, &output, &run, &report, &error) == B2ND_EXEC_ERR_UNSUPPORTED);
      assert(report.tasks == 0 && report.decodes == 0 && report.write_items == 0);
      int16_t actual[257];
      assert(b2nd_to_cbuffer(array, actual, sizeof(actual)) == 0 && !memcmp(actual, values, sizeof(actual)));
      char path[] = "public-exec-stream-alias.b2nd";
      blosc2_remove_urlpath(path);
      assert(b2nd_save(array, path) == 0);
      b2nd_array_t *reader = NULL, *writer = NULL;
      assert(b2nd_open(path, &reader) == 0);
      assert(b2nd_open("./public-exec-stream-alias.b2nd", &writer) == 0);
      input.as.array = reader;
      output.as.array = writer;
      bool admitted = true;
      assert(b2nd_schedule_admit(schedule, &input, 1, &output, &admitted, &error) == B2ND_EXEC_SUCCESS);
      assert(!admitted);
      assert(b2nd_execute(schedule, &input, 1, &output, &run, &report, &error) == B2ND_EXEC_ERR_UNSUPPORTED);
      assert(report.tasks == 0 && report.decodes == 0 && report.write_items == 0);
      assert(b2nd_to_cbuffer(writer, actual, sizeof(actual)) == 0 && !memcmp(actual, values, sizeof(actual)));
      b2nd_free(reader);
      b2nd_free(writer);
      blosc2_remove_urlpath(path);
      b2nd_schedule_free(schedule);
      b2nd_plan_free(plan);
    }
    b2nd_free(array);
  }
}

static void check_streamed_multidimensional_reduction(void) {
  enum {ROWS = 11, LANES = 3, COLS = 13};
  int32_t values[ROWS * LANES * COLS];
  for (int i = 0; i < ROWS * LANES * COLS; i++) values[i] = i - 257;
  b2nd_exec_input_spec_t spec = {"x", B2ND_DTYPE_INT32, sizeof(int32_t)};
  b2nd_reduce_options_t reduce = B2ND_REDUCE_OPTIONS_INITIALIZER;
  reduce.reduction = B2ND_REDUCTION_SUM;
  reduce.has_axes = true;
  reduce.naxes = 1;
  reduce.axes[0] = 1;
  reduce.keepdims = true;
  b2nd_expr_options_t expr = B2ND_EXPR_OPTIONS_INITIALIZER;
  expr.reduce = &reduce;
  b2nd_exec_error_t error = B2ND_EXEC_ERROR_INITIALIZER;
  b2nd_plan_t *plan = NULL;
  assert(b2nd_plan_from_expr("x + x", &spec, 1, NULL, &expr, &plan, &error) == B2ND_EXEC_SUCCESS);
  b2nd_exec_input_meta_t meta = B2ND_EXEC_INPUT_META_INITIALIZER;
  meta.dtype = B2ND_DTYPE_INT32;
  meta.itemsize = sizeof(int32_t);
  meta.ndim = 3;
  meta.shape[0] = ROWS;
  meta.shape[1] = LANES;
  meta.shape[2] = COLS;
  b2nd_schedule_t *schedule = NULL;
  assert(b2nd_schedule_create(plan, &meta, 1, NULL, &schedule, &error) == B2ND_EXEC_SUCCESS);

  blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
  cp.typesize = sizeof(int64_t);
  blosc2_storage storage = BLOSC2_STORAGE_DEFAULTS;
  storage.cparams = &cp;
  int64_t shape[] = {ROWS, 1, COLS};
  int32_t chunks[] = {4, 1, 5}, blocks[] = {3, 1, 2};
  b2nd_context_t *ctx = b2nd_create_ctx(&storage, 3, shape, chunks, blocks, "=i8", 0, NULL, 0);
  b2nd_array_t *target = NULL;
  assert(ctx && b2nd_zeros(ctx, &target) == 0);
  b2nd_free_ctx(ctx);
  b2nd_operand_t input = TEST_OPERAND_INITIALIZER;
  input.kind = B2ND_OPERAND_VIEW;
  input.as.view.base = values;
  input.as.view.capacity = sizeof(values);
  input.as.view.strides[0] = LANES * COLS * sizeof(int32_t);
  input.as.view.strides[1] = COLS * sizeof(int32_t);
  input.as.view.strides[2] = sizeof(int32_t);
  b2nd_output_t output = TEST_OUTPUT_INITIALIZER;
  output.as.array = target;
  b2nd_run_options_t run = B2ND_RUN_OPTIONS_INITIALIZER;
  run.max_output_bytes = 2 * (size_t)target->extchunknitems * sizeof(int64_t) + BLOSC2_MAX_OVERHEAD;
  int64_t actual[ROWS * COLS];
  assert(run.max_output_bytes < sizeof(actual));
  b2nd_exec_report_t report = B2ND_EXEC_REPORT_INITIALIZER;
  assert(b2nd_execute(schedule, &input, 1, &output, &run, &report, &error) == B2ND_EXEC_SUCCESS);
  assert(report.output_buffer_bytes == run.max_output_bytes && report.write_items == ROWS * COLS);
  assert(b2nd_to_cbuffer(target, actual, sizeof(actual)) == 0);
  for (int r = 0; r < ROWS; r++) {
    for (int c = 0; c < COLS; c++) {
      int64_t expected = 0;
      for (int i = 0; i < LANES; i++) expected += 2 * values[(r * LANES + i) * COLS + c];
      assert(actual[r * COLS + c] == expected);
    }
  }
  b2nd_free(target);
  b2nd_schedule_free(schedule);
  b2nd_plan_free(plan);

  reduce.reduction = B2ND_REDUCTION_CUMULATIVE_SUM;
  reduce.include_initial = true;
  reduce.keepdims = false;
  cp.typesize = sizeof(int32_t);
  int32_t source_chunks[] = {6, 2, 7}, source_blocks[] = {2, 1, 3};
  ctx = b2nd_create_ctx(&storage, 3, meta.shape, source_chunks, source_blocks, "=i4", 0, NULL, 0);
  b2nd_array_t *stored = NULL;
  assert(ctx && b2nd_from_cbuffer(ctx, &stored, values, sizeof(values)) == 0);
  b2nd_free_ctx(ctx);
  cp.typesize = sizeof(int64_t);
  for (int axis = 0; axis < 3; axis++) {
    reduce.axes[0] = axis - 3;
    assert(b2nd_plan_from_expr("x + x", &spec, 1, NULL, &expr, &plan, &error) == B2ND_EXEC_SUCCESS);
    b2nd_schedule_options_t opts = B2ND_SCHEDULE_OPTIONS_INITIALIZER;
    opts.tile_items = 2;
    assert(b2nd_schedule_create(plan, &meta, 1, &opts, &schedule, &error) == B2ND_EXEC_SUCCESS);
    int64_t scan_shape[] = {ROWS, LANES, COLS};
    scan_shape[axis]++;
    size_t items = (size_t)(scan_shape[0] * scan_shape[1] * scan_shape[2]);
    ctx = b2nd_create_ctx(&storage, 3, scan_shape, chunks, blocks, "=i8", 0, NULL, 0);
    assert(ctx && b2nd_zeros(ctx, &target) == 0);
    b2nd_free_ctx(ctx);
    output.as.array = target;
    size_t prefixes = (size_t)chunks[(axis + 1) % 3] * (size_t)chunks[(axis + 2) % 3];
    run.max_output_bytes = 2 * (size_t)target->extchunknitems * sizeof(int64_t) +
        BLOSC2_MAX_OVERHEAD + prefixes * sizeof(uint64_t);
    int64_t scanned[(ROWS + 1) * (LANES + 1) * (COLS + 1)];
    assert(run.max_output_bytes < items * sizeof(int64_t));
    b2nd_operand_t scan_input = input;
    if (axis == 0) {
      scan_input.kind = B2ND_OPERAND_ARRAY;
      scan_input.as.array = stored;
    }
    run.max_output_bytes--;
    assert(b2nd_execute(schedule, &scan_input, 1, &output, &run, &report, &error) == B2ND_EXEC_ERR_INVALID_ARG);
    assert(report.tasks == 0 && report.write_items == 0);
    run.max_output_bytes++;
    assert(b2nd_execute(schedule, &scan_input, 1, &output, &run, &report, &error) == B2ND_EXEC_SUCCESS);
    assert(report.output_buffer_bytes == run.max_output_bytes && report.write_items == items);
    assert(b2nd_to_cbuffer(target, scanned, (int64_t)(items * sizeof(int64_t))) == 0);
    for (int r = 0; r < scan_shape[0]; r++) {
      for (int l = 0; l < scan_shape[1]; l++) {
        for (int c = 0; c < scan_shape[2]; c++) {
          int coord[] = {r, l, c};
          int count = coord[axis];
          int64_t expected = 0;
          for (int p = 0; p < count; p++) {
            coord[axis] = p;
            expected += 2 * values[(coord[0] * LANES + coord[1]) * COLS + coord[2]];
          }
          assert(scanned[(r * scan_shape[1] + l) * scan_shape[2] + c] == expected);
        }
      }
    }
    b2nd_free(target);
    b2nd_schedule_free(schedule);
    b2nd_plan_free(plan);
  }
  b2nd_free(stored);
}

static void check_streamed_decode_failure(void) {
  const size_t count = 8193;
  int16_t *values = malloc(count * sizeof(*values));
  int64_t *actual = malloc(count * sizeof(*actual));
  assert(values && actual);
  for (size_t i = 0; i < count; i++) values[i] = (int16_t)(i % 127);
  int64_t shape[] = {(int64_t)count};
  int32_t chunks[] = {1024}, blocks[] = {128};
  blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
  cp.typesize = 2;
  cp.compcode = BLOSC_BLOSCLZ;
  cp.nthreads = 1;
  blosc2_storage storage = BLOSC2_STORAGE_DEFAULTS;
  storage.cparams = &cp;
  b2nd_context_t *ctx = b2nd_create_ctx(&storage, 1, shape, chunks, blocks, "=i2", 0, NULL, 0);
  b2nd_array_t *input_array = NULL;
  assert(ctx && b2nd_from_cbuffer(ctx, &input_array, values, (int64_t)(count * 2)) == 0);
  b2nd_free_ctx(ctx);
  uint8_t *last = input_array->sc->data[input_array->sc->nchunks - 1];
  assert(!(last[BLOSC2_CHUNK_FLAGS] & BLOSC_MEMCPYED));
  /* Keep admitted headers intact; fail payload decoding only after earlier tiles wrote. */
  memset(last + BLOSC_EXTENDED_HEADER_LENGTH, 0x7f, sizeof(int32_t));
  cp.typesize = 8;
  chunks[0] = 257;
  blocks[0] = 17;
  ctx = b2nd_create_ctx(&storage, 1, shape, chunks, blocks, "=i8", 0, NULL, 0);
  b2nd_array_t *target = NULL;
  assert(ctx && b2nd_zeros(ctx, &target) == 0);
  b2nd_free_ctx(ctx);
  b2nd_exec_input_spec_t spec = {"x", B2ND_DTYPE_INT16, 2};
  b2nd_reduce_options_t reduce = B2ND_REDUCE_OPTIONS_INITIALIZER;
  reduce.reduction = B2ND_REDUCTION_CUMULATIVE_SUM;
  b2nd_expr_options_t expr = B2ND_EXPR_OPTIONS_INITIALIZER;
  expr.reduce = &reduce;
  b2nd_plan_t *plan = NULL;
  b2nd_exec_error_t error = B2ND_EXEC_ERROR_INITIALIZER;
  assert(b2nd_plan_from_expr("x + x", &spec, 1, NULL, &expr, &plan, &error) == B2ND_EXEC_SUCCESS);
  b2nd_exec_input_meta_t meta = B2ND_EXEC_INPUT_META_INITIALIZER;
  meta.dtype = B2ND_DTYPE_INT16;
  meta.itemsize = 2;
  meta.ndim = 1;
  meta.shape[0] = (int64_t)count;
  b2nd_schedule_t *schedule = NULL;
  assert(b2nd_schedule_create(plan, &meta, 1, NULL, &schedule, &error) == B2ND_EXEC_SUCCESS);
  b2nd_operand_t input = TEST_OPERAND_INITIALIZER;
  input.kind = B2ND_OPERAND_ARRAY;
  input.as.array = input_array;
  b2nd_output_t output = TEST_OUTPUT_INITIALIZER;
  output.kind = B2ND_OUTPUT_ARRAY;
  output.as.array = target;
  b2nd_run_options_t run = B2ND_RUN_OPTIONS_INITIALIZER;
  run.max_output_bytes = 2 * (size_t)target->extchunknitems * 8 + BLOSC2_MAX_OVERHEAD;
  b2nd_exec_report_t report = B2ND_EXEC_REPORT_INITIALIZER;
  assert(b2nd_execute(schedule, &input, 1, &output, &run, &report, &error) == B2ND_EXEC_ERR_EVAL);
  assert(report.tasks == 1 && report.write_items > 0 && report.write_items < count);
  assert(b2nd_to_cbuffer(target, actual, (int64_t)(count * 8)) == 0);
  assert(actual[1] == 2 && actual[count - 1] == 0);
  b2nd_schedule_free(schedule);
  b2nd_plan_free(plan);
  b2nd_free(target);
  b2nd_free(input_array);
  free(actual);
  free(values);
}

static void check_inplace_scans(void) {
  for (int axis = -1; axis <= 1; axis++) {
    for (int reversed = 0; reversed < 2; reversed++) {
      if (axis == -1 && reversed) continue;
      b2nd_exec_input_spec_t spec = {"x", B2ND_DTYPE_INT64, 8};
      b2nd_reduce_options_t reduce = B2ND_REDUCE_OPTIONS_INITIALIZER;
      reduce.reduction = B2ND_REDUCTION_CUMULATIVE_SUM;
      reduce.has_axes = axis != -1;
      reduce.naxes = axis == -1 ? 0 : 1;
      reduce.axes[0] = axis;
      b2nd_expr_options_t expr = B2ND_EXPR_OPTIONS_INITIALIZER;
      expr.reduce = &reduce;
      b2nd_plan_t *plan = NULL;
      b2nd_exec_error_t error = B2ND_EXEC_ERROR_INITIALIZER;
      assert(b2nd_plan_from_expr("x + x", &spec, 1, NULL, &expr, &plan, &error) == B2ND_EXEC_SUCCESS);
      b2nd_exec_input_meta_t meta = B2ND_EXEC_INPUT_META_INITIALIZER;
      meta.dtype = B2ND_DTYPE_INT64;
      meta.itemsize = 8;
      meta.ndim = 2;
      meta.shape[0] = 2;
      meta.shape[1] = 7;
      b2nd_schedule_t *schedule = NULL;
      assert(b2nd_schedule_create(plan, &meta, 1, NULL, &schedule, &error) == B2ND_EXEC_SUCCESS);
      int64_t values[15], reference[14];
      for (size_t i = 0; i < 15; i++) values[i] = (int64_t)i + 1;
      for (size_t i = 0; i < 14; i++) reference[i] = 2 * values[i];
      if (axis == -1) {
        for (size_t i = 1; i < 14; i++) reference[i] += reference[i - 1];
      } else if (axis == 0) {
        for (size_t i = 7; i < 14; i++) reference[i] += reference[i - 7];
      } else {
        for (size_t row = 0; row < 2; row++) {
          if (reversed) {
            for (size_t col = 6; col-- > 0;) reference[row * 7 + col] += reference[row * 7 + col + 1];
          } else {
            for (size_t col = 1; col < 7; col++) reference[row * 7 + col] += reference[row * 7 + col - 1];
          }
        }
      }
      b2nd_operand_t input = TEST_OPERAND_INITIALIZER;
      input.kind = B2ND_OPERAND_VIEW;
      input.as.view.base = values;
      input.as.view.capacity = sizeof(values);
      input.as.view.offset = reversed ? 6 * 8 : 0;
      input.as.view.strides[0] = 7 * 8;
      input.as.view.strides[1] = reversed ? -8 : 8;
      b2nd_output_t output = TEST_OUTPUT_INITIALIZER;
      output.kind = B2ND_OUTPUT_VIEW;
      output.as.view.base = values;
      output.as.view.capacity = sizeof(values);
      output.as.view.offset = input.as.view.offset;
      output.as.view.strides[0] = axis == -1 ? 8 : 7 * 8;
      output.as.view.strides[1] = input.as.view.strides[1];
      b2nd_run_options_t run = B2ND_RUN_OPTIONS_INITIALIZER;
      run.max_output_bytes = 0;
      run.workers = 4;
      b2nd_exec_report_t report = B2ND_EXEC_REPORT_INITIALIZER;
      assert(b2nd_execute(schedule, &input, 1, &output, &run, &report, &error) == B2ND_EXEC_SUCCESS);
      assert(report.staging_bytes == 0 && memcmp(values, reference, sizeof(reference)) == 0);
      if (!reversed) {
        int64_t saved[15];
        memcpy(saved, values, sizeof(saved));
        output.as.view.offset = 8;
        assert(b2nd_execute(schedule, &input, 1, &output, &run, &report, &error) != B2ND_EXEC_SUCCESS);
        assert(memcmp(values, saved, sizeof(saved)) == 0);
      }
      b2nd_schedule_free(schedule);
      b2nd_plan_free(plan);
    }
  }
}

static void check_scan_first_value_bits(void) {
  const uint64_t patterns[] = {UINT64_C(0x8000000000000000), UINT64_C(0x7ff8000000000042), UINT64_C(0x7ff0000000000042)};
  for (int product = 0; product < 2; product++) {
    for (int initial = 0; initial < 2; initial++) {
      b2nd_exec_input_spec_t spec = {"x", B2ND_DTYPE_FLOAT64, 8};
      b2nd_reduce_options_t reduce = B2ND_REDUCE_OPTIONS_INITIALIZER;
      reduce.reduction = product ? B2ND_REDUCTION_CUMULATIVE_PROD : B2ND_REDUCTION_CUMULATIVE_SUM;
      reduce.include_initial = initial != 0;
      b2nd_expr_options_t expr = B2ND_EXPR_OPTIONS_INITIALIZER;
      expr.reduce = &reduce;
      b2nd_plan_t *plan = NULL;
      b2nd_exec_error_t error = B2ND_EXEC_ERROR_INITIALIZER;
      assert(b2nd_plan_from_expr("x", &spec, 1, NULL, &expr, &plan, &error) == B2ND_EXEC_SUCCESS);
      b2nd_exec_input_meta_t meta = B2ND_EXEC_INPUT_META_INITIALIZER;
      meta.dtype = B2ND_DTYPE_FLOAT64;
      meta.itemsize = 8;
      meta.ndim = 1;
      meta.shape[0] = 1;
      b2nd_schedule_t *schedule = NULL;
      assert(b2nd_schedule_create(plan, &meta, 1, NULL, &schedule, &error) == B2ND_EXEC_SUCCESS);
      for (size_t sample = 0; sample < 3; sample++) {
        b2nd_operand_t input = TEST_OPERAND_INITIALIZER;
        input.kind = B2ND_OPERAND_VIEW;
        input.as.view.base = &patterns[sample];
        input.as.view.capacity = sizeof(uint64_t);
        input.as.view.strides[0] = sizeof(uint64_t);
        uint64_t actual[2] = {0, 0};
        b2nd_output_t output = TEST_OUTPUT_INITIALIZER;
        output.kind = B2ND_OUTPUT_VIEW;
        output.as.view.base = actual;
        output.as.view.capacity = (1 + (size_t)initial) * sizeof(uint64_t);
        output.as.view.strides[0] = sizeof(uint64_t);
        b2nd_exec_report_t report = B2ND_EXEC_REPORT_INITIALIZER;
        assert(b2nd_execute(schedule, &input, 1, &output, NULL, &report, &error) == B2ND_EXEC_SUCCESS);
        assert(actual[initial] == patterns[sample]);
        if (initial) assert(actual[0] == (product ? UINT64_C(0x3ff0000000000000) : 0));
        assert(report.fp.flags == 0);
      }
      b2nd_schedule_free(schedule);
      b2nd_plan_free(plan);
    }
  }
}

static void expression_mask_contract(void) {
  int32_t values[] = {-1, 0, 1, 2};
  b2nd_exec_node_t nodes[] = {B2ND_EXEC_NODE_INITIALIZER, B2ND_EXEC_NODE_INITIALIZER,
      B2ND_EXEC_NODE_INITIALIZER, B2ND_EXEC_NODE_INITIALIZER};
  for (size_t i = 0; i < 4; i++) nodes[i].id = (uint32_t)i;
  nodes[0].op = B2ND_OP_INPUT;
  nodes[0].dtype = B2ND_DTYPE_INT32;
  nodes[0].itemsize = 4;
  nodes[1].op = B2ND_OP_ADD;
  nodes[1].nargs = 2;
  nodes[2].op = B2ND_OP_GT;
  nodes[2].nargs = 2;
  nodes[2].args[0] = 1;
  nodes[3].op = B2ND_OP_MEAN;
  nodes[3].nargs = 1;
  nodes[3].args[0] = 1;
  nodes[3].has_where = true;
  nodes[3].where = 2;
  b2nd_exec_graph_t graph = B2ND_EXEC_GRAPH_INITIALIZER;
  graph.nodes = nodes;
  graph.nnodes = 4;
  graph.ninputs = 1;
  graph.root = 3;
  b2nd_exec_error_t error = B2ND_EXEC_ERROR_INITIALIZER;
  b2nd_plan_t *plan = NULL;
  /* Shared arithmetic in value/mask must stay inside one bounded plan. */
  assert(b2nd_plan_from_graph(&graph, NULL, &plan, &error) == B2ND_EXEC_SUCCESS);
  b2nd_exec_input_meta_t meta = B2ND_EXEC_INPUT_META_INITIALIZER;
  meta.dtype = B2ND_DTYPE_INT32;
  meta.itemsize = 4;
  meta.ndim = 1;
  meta.shape[0] = 4;
  b2nd_schedule_options_t sopts = B2ND_SCHEDULE_OPTIONS_INITIALIZER;
  sopts.tile_items = 3;
  b2nd_schedule_t *schedule = NULL;
  assert(b2nd_schedule_create(plan, &meta, 1, &sopts, &schedule, &error) == B2ND_EXEC_SUCCESS);
  blosc2_storage storage = BLOSC2_STORAGE_DEFAULTS;
  blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
  cp.typesize = 4;
  storage.cparams = &cp;
  int64_t shape[] = {4};
  int32_t chunks[] = {3}, blocks[] = {2};
  b2nd_context_t *ctx = b2nd_create_ctx(&storage, 1, shape, chunks, blocks, "=i4", 0, NULL, 0);
  b2nd_array_t *array = NULL;
  assert(ctx && b2nd_from_cbuffer(ctx, &array, values, sizeof(values)) == 0);
  b2nd_free_ctx(ctx);
  for (int stored = 0; stored < 3; stored++) {
    b2nd_field_reader_t *reader = NULL;
    b2nd_operand_t input = TEST_OPERAND_INITIALIZER;
    input.kind = stored ? B2ND_OPERAND_ARRAY : B2ND_OPERAND_VIEW;
    if (stored == 2) {
      int64_t start[] = {3}, step[] = {-1}, length[] = {4};
      assert(b2nd_field_reader_open(array, 0, 4, 1024, &reader) == 0);
      assert(b2nd_field_reader_select(reader, start, step, length) == 0);
      input.kind = B2ND_OPERAND_SOURCE;
      input.as.source = (b2nd_source_t){.dtype=B2ND_DTYPE_INT32, .itemsize=4,
          .ndim=1, .shape={4}, .context=reader, .read=selected_field_read};
    } else if (stored) input.as.array = array;
    else {
      input.as.view.base = values;
      input.as.view.capacity = sizeof(values);
      input.as.view.strides[0] = 4;
    }
    double actual = -999;
    b2nd_output_t output = TEST_OUTPUT_INITIALIZER;
    output.kind = B2ND_OUTPUT_VIEW;
    output.as.view.base = &actual;
    output.as.view.capacity = sizeof(actual);
    b2nd_exec_report_t report = B2ND_EXEC_REPORT_INITIALIZER;
    assert(b2nd_execute(schedule, &input, 1, &output, NULL, &report, &error) == B2ND_EXEC_SUCCESS);
    assert(actual == 3 && report.map_calls > 0);
    assert(report.tasks == 1 && report.mapped_bytes < 1024);
    b2nd_field_reader_free(reader);
  }
  b2nd_free(array);
  b2nd_schedule_free(schedule);
  b2nd_plan_free(plan);

  nodes[3].op = B2ND_OP_ARGMAX;
  assert(b2nd_plan_from_graph(&graph, NULL, &plan, &error) == B2ND_EXEC_SUCCESS);
  assert(b2nd_schedule_create(plan, &meta, 1, &sopts, &schedule, &error) == B2ND_EXEC_SUCCESS);
  b2nd_operand_t input = TEST_OPERAND_INITIALIZER;
  input.kind = B2ND_OPERAND_VIEW;
  input.as.view.base = values;
  input.as.view.capacity = sizeof(values);
  input.as.view.strides[0] = 4;
  int64_t index = -1;
  b2nd_output_t output = TEST_OUTPUT_INITIALIZER;
  output.kind = B2ND_OUTPUT_VIEW;
  output.as.view.base = &index;
  output.as.view.capacity = sizeof(index);
  assert(b2nd_execute(schedule, &input, 1, &output, NULL, NULL, &error) == B2ND_EXEC_SUCCESS);
  assert(index == 1);
  values[2] = values[3] = 0;
  assert(b2nd_execute(schedule, &input, 1, &output, NULL, NULL, &error) == B2ND_EXEC_ERR_EVAL);
  assert(index == 1);
  b2nd_schedule_free(schedule);
  b2nd_plan_free(plan);

  /* The first maximum is finite, with a signaling float32 NaN in its low word. */
  double finite[] = {0, -1, 0.5, 0};
  uint64_t bits = UINT64_C(0x3ff000007f800001);
  memcpy(finite, &bits, sizeof(bits));
  nodes[0].dtype = meta.dtype = B2ND_DTYPE_FLOAT64;
  nodes[0].itemsize = meta.itemsize = 8;
  nodes[3].op = B2ND_OP_MAX;
  assert(b2nd_plan_from_graph(&graph, NULL, &plan, &error) == B2ND_EXEC_SUCCESS);
  assert(b2nd_schedule_create(plan, &meta, 1, &sopts, &schedule, &error) == B2ND_EXEC_SUCCESS);
  input.as.view.base = finite;
  input.as.view.capacity = sizeof(finite);
  input.as.view.strides[0] = 8;
  double best = 0;
  output.as.view.base = &best;
  b2nd_exec_report_t report = B2ND_EXEC_REPORT_INITIALIZER;
  assert(b2nd_execute(schedule, &input, 1, &output, NULL, &report, &error) == B2ND_EXEC_SUCCESS);
  assert(best == finite[0] * 2 && !report.fp.flags);
  b2nd_schedule_free(schedule);
  /* The alternating mask accepts 130 lanes with the winner in the final partial batch. */
  double alternating[261];
  for (int i = 0; i < 261; ++i) alternating[i] = i % 2 ? finite[0] : -10;
  alternating[259] = 4;
  meta.shape[0] = sopts.tile_items = 261;
  input.as.view.base = alternating;
  input.as.view.capacity = sizeof(alternating);
  assert(b2nd_schedule_create(plan, &meta, 1, &sopts, &schedule, &error) == B2ND_EXEC_SUCCESS);
  assert(b2nd_execute(schedule, &input, 1, &output, NULL, &report, &error) == B2ND_EXEC_SUCCESS);
  assert(best == 8 && !report.fp.flags);
  b2nd_schedule_free(schedule);
  b2nd_plan_free(plan);
}

static void check_text_views(void) {
  const uint32_t data[][3] = {{'c',0,0}, {'c',0,'b'}, {256,0,0}, {255,0,0}};
  const uint32_t key = 255;
  b2nd_view_t v[2] = {
    {.dtype=B2ND_DTYPE_STRING, .base=data, .capacity=sizeof(data), .itemsize=12,
     .ndim=1, .shape={4}, .strides={12}},
    {.dtype=B2ND_DTYPE_STRING, .base=&key, .capacity=4, .itemsize=4}
  };
  size_t idx[] = {2,3,1,0};
  uint8_t values[4];
  b2nd_source_t src;
  assert(b2nd_bind_text(v, NULL, NULL, B2ND_TEXT_GT, 0, &src) == 0);
  assert(src.ndim == 1 && src.shape[0] == 4 && src.dtype == B2ND_DTYPE_BOOL);
  assert(src.read(src.context, idx, 4, values, sizeof(values), NULL) == 0);
  assert(values[0] && !values[1] && !values[2] && !values[3]);
  assert(src.read(src.context, idx, 4, values, 3, NULL) == B2ND_EXEC_ERR_INVALID_ARG);
  b2nd_release_views(&src, 1, NULL);
  b2nd_source_t readers[2] = {0};
  b2nd_view_t raw = v[0];
  raw.dtype = B2ND_DTYPE_BYTES;
  assert(b2nd_bind_views(&raw, NULL, 1, 0, readers) == 0);
  readers[0].dtype = B2ND_DTYPE_STRING;
  assert(b2nd_bind_text(v, NULL, readers, B2ND_TEXT_GT, 0, &src) == 0);
  assert(src.read(src.context, idx, 4, values, sizeof(values), NULL) == 0);
  assert(values[0] && !values[1] && !values[2] && !values[3]);
  b2nd_release_views(&src, 1, NULL);
  uint32_t first[3];
  assert(readers[0].read(readers[0].context, idx, 1, first, sizeof(first), NULL) == 0 && first[0] == 256);
  readers[0].shape[0] = -1;
  assert(b2nd_bind_text(v, NULL, readers, B2ND_TEXT_GT, 0, &src) == B2ND_EXEC_ERR_INVALID_ARG);
  b2nd_release_views(readers, 1, NULL);
  v[1].base = data;
  assert(b2nd_bind_text(v, NULL, NULL, B2ND_TEXT_EQ, 0, &src) == 0);
  assert(src.read(src.context, idx, 4, values, sizeof(values), NULL) == 0);
  assert(!values[2] && values[3]);  /* An embedded zero is not padding. */
  b2nd_release_views(&src, 1, NULL);
  v[0].itemsize = 11;
  assert(b2nd_bind_text(v, NULL, NULL, B2ND_TEXT_EQ, 0, &src) == B2ND_EXEC_ERR_INVALID_ARG);
}

static void check_time_counts(void) {
  int64_t dates[] = {-1, 0, 100, INT64_MIN}, actual[4], shape = 4;
  int32_t chunk = 3, block = 2;
  blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
  cp.typesize = 8;
  blosc2_storage storage = {.cparams = &cp};
  b2nd_context_t *ctx = b2nd_create_ctx(&storage, 1, &shape, &chunk, &block, "=M8[2ms]", 0, NULL, 0);
  b2nd_array_t *src, *out;
  assert(ctx && b2nd_from_cbuffer(ctx, &src, dates, sizeof(dates)) == 0);
  b2nd_free_ctx(ctx);
  ctx = b2nd_create_ctx(&storage, 1, &shape, &chunk, &block, "=m8[ms]", 0, NULL, 0);
  assert(ctx && b2nd_empty(ctx, &out) == 0);
  b2nd_free_ctx(ctx);
  b2nd_operand_t input = TEST_OPERAND_INITIALIZER;
  input.kind = B2ND_OPERAND_ARRAY;
  input.as.array = src;
  b2nd_output_t output = TEST_OUTPUT_INITIALIZER;
  output.kind = B2ND_OUTPUT_ARRAY;
  output.as.array = out;
  b2nd_exec_error_t error = B2ND_EXEC_ERROR_INITIALIZER;
  const char *names[] = {"x"};
  assert(b2nd_eval_into("where(x == -9223372036854775807 - 1, x, x * 2 - 3)",
                        names, &input, 1, NULL, &output, &error) == 0);
  assert(b2nd_to_cbuffer(out, actual, sizeof(actual)) == 0);
  assert(actual[0] == -5 && actual[1] == -3 && actual[2] == 197 && actual[3] == INT64_MIN);
  b2nd_free(out);
  b2nd_free(src);
}

static void check_row_projection(void) {
  int32_t matrix[] = {1, 2, 3, 4, 5, 6}, result[4];
  b2nd_view_t table = {.base=matrix, .capacity=sizeof(matrix), .dtype=B2ND_DTYPE_INT32,
                       .ndim=2, .itemsize=4, .shape={3,2}, .strides={8,4}};
  int64_t rows[] = {2, 0, 2, 1};
  size_t pick[] = {0, 3, 5, 6};
  b2nd_source_t column;
  assert(b2nd_bind_views(&table, NULL, 1, 0, &column) == 0);
  assert(b2nd_project_rows(&column, NULL, 1) < 0);
  assert(b2nd_project_rows(&column, (int64_t[]){-1}, 1) < 0);
  assert(b2nd_project_rows(&column, (int64_t[]){3}, 1) < 0);
  assert(b2nd_project_rows(&column, rows, 4) == 0);
  assert(column.shape[0] == 4 && column.shape[1] == 2);
  assert(b2nd_project_rows(&column, rows, 4) < 0);
  assert(column.read(column.context, pick, 4, result, sizeof(result)-1, NULL) < 0);
  assert(column.read(column.context, pick, 4, result, sizeof(result), NULL) == 0);
  assert(!memcmp(result, (int32_t[]){5,2,6,3}, sizeof(result)));
  double norms[4];
  int8_t axes[] = {0, 1};
  assert(b2nd_norm(&column, axes+1, 1, B2ND_NORM_POWER, 2, 0, norms, 4) == 0);
  assert(norms[0] == sqrt(61) && norms[1] == sqrt(5) && norms[2] == sqrt(61) && norms[3] == 5);
  assert(b2nd_norm(&column, axes, 2, B2ND_NORM_POWER, 1, 0, norms, 1) == 0 && norms[0] == 18);
  assert(b2nd_norm(&column, axes, 2, B2ND_NORM_POWER, -INFINITY, 0, norms, 1) == 0 && norms[0] == 3);
  assert(b2nd_norm(&column, NULL, 0, B2ND_NORM_FROBENIUS, 0, 0, norms, 1) == 0 && norms[0] == sqrt(152));
  assert(b2nd_norm(&column, axes, 2, B2ND_NORM_POWER, 3, 0, norms, 1) < 0);
  assert(b2nd_norm(&column, (int8_t[]){0,0}, 2, B2ND_NORM_POWER, 1, 0, norms, 1) < 0);
  assert(b2nd_norm(&column, axes, 1, B2ND_NORM_POWER, 1, 0, norms, 1) < 0);
  assert(b2nd_norm(&column, axes, 2, B2ND_NORM_POWER, 2, 47, norms, 1) == B2ND_EXEC_ERR_UNSUPPORTED);
  assert(b2nd_norm(&column, axes, 2, B2ND_NORM_POWER, 2, 48, norms, 1) == 0);
  /* The Gram matrix has trace 152 and determinant 44. */
  assert(fabs(norms[0] - sqrt(76 + sqrt(76*76-44))) < 1e-12);
  pick[0] = 8;
  assert(column.read(column.context, pick, 1, result, sizeof(result), NULL) < 0);
  b2nd_release_views(&column, 1, NULL);
  assert(!column.read);
  float z[] = {3,4,0,0,0,0,0,-2};
  b2nd_view_t cm = {.base=z, .capacity=sizeof(z), .dtype=B2ND_DTYPE_COMPLEX64,
                    .ndim=2, .itemsize=8, .shape={2,2}, .strides={16,8}};
  assert(b2nd_bind_views(&cm, NULL, 1, 0, &column) == 0);
  assert(b2nd_norm(&column, axes, 2, B2ND_NORM_NUCLEAR, 0, 192, norms, 1) == 0);
  assert(fabs(norms[0] - 7) < 1e-12);
  assert(b2nd_norm(&column, axes, 2, B2ND_NORM_POWER, -2, 192, norms, 1) == 0);
  assert(fabs(norms[0] - 2) < 1e-12);
  b2nd_release_views(&column, 1, NULL);
  assert(b2nd_bind_views(&table, NULL, 1, 0, &column) == 0);
  assert(b2nd_project_rows(&column, NULL, 0) == 0 && !column.shape[0]);
  assert(column.read(column.context, NULL, 0, NULL, 0, NULL) == 0);
  assert(column.read(column.context, pick, 1, result, sizeof(result), NULL) < 0);
  assert(b2nd_norm(&column, axes, 1, B2ND_NORM_POWER, INFINITY, 0, norms, 2) == 0);
  assert(norms[0] == 0 && norms[1] == 0);
  assert(b2nd_norm(&column, axes, 1, B2ND_NORM_POWER, -INFINITY, 0, norms, 2) < 0);
  b2nd_release_views(&column, 1, NULL);
  double dependent[] = {1,1,1,1,1,1,1,1,1};
  b2nd_view_t rank_one = {.base=dependent, .capacity=sizeof(dependent), .dtype=B2ND_DTYPE_FLOAT64,
                          .ndim=2, .itemsize=8, .shape={3,3}, .strides={24,8}};
  assert(b2nd_bind_views(&rank_one, NULL, 1, 0, &column) == 0);
  assert(b2nd_norm(&column, axes, 2, B2ND_NORM_POWER, 2, 96, norms, 1) == 0);
  assert(fabs(norms[0] - 3) < 1e-12);
  b2nd_release_views(&column, 1, NULL);
}

static void check_bound_views(void) {
  uint16_t words[257], encoded[257];
  float decoded[257];
  size_t idx[257];
  b2nd_view_t view = {.base=words, .capacity=sizeof(words), .dtype=B2ND_DTYPE_FLOAT32,
                      .ndim=1, .itemsize=2, .shape={257}, .strides={-2}, .offset=512};
  b2nd_source_t source;
  assert(b2nd_bind_views(&view, NULL, 1, 0, &source) == 0);
  unsigned flags = 0;
  for (unsigned first = 0; first < 65536; first += 257) {
    size_t n = first == 65535 ? 1 : 257;
    for (size_t i = 0; i < n; i++) {
      words[i] = (uint16_t)(first + i);
      idx[i] = 256-i;
    }
    assert(source.read(source.context, idx, n, decoded, sizeof(decoded), NULL) == 0);
    assert(b2nd_pack_float16(decoded, n, encoded, sizeof(encoded), &flags) == 0);
    for (size_t i = 0; i < n; i++) {
      if ((words[i] & 0x7fff) > 0x7c00) assert(isnan(decoded[i]));
      else assert(words[i] == encoded[i]);
    }
  }
  assert(!flags);
  float limits[] = {65520.0f, 0x1p-25f, 0x1.002p0f, -0.0f};
  assert(b2nd_pack_float16(limits, 4, encoded, 7, &flags) < 0);
  assert(b2nd_pack_float16(limits, 4, encoded, 8, &flags) == 0);
  assert(flags == (B2ND_FP_UNDERFLOW | B2ND_FP_OVERFLOW));
  assert(encoded[0] == 0x7c00 && !encoded[1] && encoded[2] == 0x3c00 && encoded[3] == 0x8000);
  idx[0] = 257;
  assert(source.read(source.context, idx, 1, decoded, 4, NULL) < 0);
  assert(source.read(source.context, idx, 1, decoded, 2, NULL) < 0);
  b2nd_release_views(&source, 1, NULL);
  view.offset--;
  assert(b2nd_bind_views(&view, NULL, 1, 0, &source) < 0);
  view.strides[0] = INT64_MIN;
  assert(b2nd_bind_views(&view, NULL, 1, 0, &source) < 0);

  /* Big-endian halves in reversed records. Rounding just the final prefixes
   * gives 2050 and 2 instead of 2048 and 0. */
  const uint8_t rows[][4] = {{0,0,0xe8,0}, {0,0,0x3c,0}, {0,0,0x3c,0}, {0,0,0x68,0}};
  int64_t shape[] = {4};
  int32_t chunks[] = {2}, blocks[] = {1};
  blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
  cp.typesize = 4;
  blosc2_storage storage = {.cparams = &cp};
  b2nd_array_t *array = NULL;
  b2nd_context_t *ctx = b2nd_create_ctx(&storage, 1, shape, chunks, blocks, "|V4", 0, NULL, 0);
  assert(ctx && b2nd_from_cbuffer(ctx, &array, rows, sizeof(rows)) == 0);
  b2nd_free_ctx(ctx);
  view = (b2nd_view_t){.offset=14, .dtype=B2ND_DTYPE_FLOAT32, .ndim=1, .itemsize=2,
                       .byte_order=B2ND_BYTE_ORDER_BIG, .shape={4}, .strides={-4}};
  b2nd_operand_t input = TEST_OPERAND_INITIALIZER;
  input.kind = B2ND_OPERAND_SOURCE;
  assert(b2nd_bind_views(&view, &array, 1, 3, &source) == B2ND_EXEC_ERR_UNSUPPORTED);
  assert(b2nd_bind_views(&view, &array, 1, 4, &source) == 0);
  idx[0] = idx[1] = 0;
  idx[2] = 3;
  assert(source.read(source.context, idx, 3, decoded, sizeof(decoded), NULL) == 0);
  assert(decoded[0] == 2048 && decoded[1] == 2048 && decoded[2] == -2048);
  size_t block_reads;
  b2nd_release_views(&source, 1, &block_reads);
  assert(block_reads == 2);
  assert(b2nd_bind_views(&view, &array, 1, 8, &input.as.source) == 0);
  b2nd_exec_node_t nodes[] = {B2ND_EXEC_NODE_INITIALIZER, B2ND_EXEC_NODE_INITIALIZER};
  nodes[0].dtype = B2ND_DTYPE_FLOAT32;
  nodes[0].itemsize = 4;
  nodes[1].id = nodes[1].nargs = 1;
  nodes[1].op = B2ND_OP_CUMULATIVE_SUM;
  nodes[1].binary16_scan = true;
  b2nd_exec_graph_t graph = B2ND_EXEC_GRAPH_INITIALIZER;
  graph.nodes = nodes;
  graph.nnodes = 2;
  graph.ninputs = graph.root = 1;
  b2nd_exec_input_meta_t meta = B2ND_EXEC_INPUT_META_INITIALIZER;
  meta.dtype = nodes[0].dtype;
  meta.itemsize = 4;
  meta.ndim = 1;
  meta.shape[0] = 4;
  b2nd_exec_error_t error = B2ND_EXEC_ERROR_INITIALIZER;
  b2nd_plan_t *plan = NULL;
  b2nd_schedule_t *schedule = NULL;
  b2nd_schedule_options_t options = B2ND_SCHEDULE_OPTIONS_INITIALIZER;
  options.tile_items = 2;
  assert(b2nd_plan_from_graph(&graph, NULL, &plan, &error) == 0);
  assert(b2nd_schedule_create(plan, &meta, 1, &options, &schedule, &error) == 0);
  b2nd_output_t out = TEST_OUTPUT_INITIALIZER;
  out.kind = B2ND_OUTPUT_VIEW;
  out.as.view.base = decoded;
  out.as.view.capacity = sizeof(decoded);
  out.as.view.strides[0] = sizeof(float);
  assert(b2nd_execute(schedule, &input, 1, &out, NULL, NULL, &error) == 0);
  assert(decoded[0] == 2048 && decoded[1] == 2048 && decoded[2] == 2048 && decoded[3] == 0);
  b2nd_schedule_free(schedule);
  b2nd_plan_free(plan);
  b2nd_exec_input_spec_t spec = {"x", B2ND_DTYPE_FLOAT32, 4};
  assert(b2nd_plan_from_expr("x + x", &spec, 1, NULL, NULL, &plan, &error) == 0);
  assert(b2nd_schedule_create(plan, &meta, 1, &options, &schedule, &error) == 0);
  chunks[0] = 3;
  blocks[0] = 2;
  cp.compcode = BLOSC_BLIZZ;
  ctx = b2nd_create_ctx(&storage, 1, shape, chunks, blocks, "=f4", 0, NULL, 0);
  b2nd_array_t *dest = NULL;
  assert(ctx && b2nd_empty(ctx, &dest) == 0);
  b2nd_free_ctx(ctx);
  out.kind = B2ND_OUTPUT_ARRAY;
  out.as.array = dest;
  assert(b2nd_execute(schedule, &input, 1, &out, NULL, NULL, &error) == 0);
  assert(b2nd_to_cbuffer(dest, decoded, 16) == 0);
  assert(decoded[0] == 4096 && decoded[1] == 2 && decoded[2] == 2 && decoded[3] == -4096);
  b2nd_view_t raw = {.offset=12, .dtype=B2ND_DTYPE_BYTES, .ndim=1, .itemsize=4,
                     .shape={4}, .strides={-4}};
  size_t reads;
  assert(b2nd_store_view(&raw, array, NULL, false, array, 8, NULL, NULL) < 0);
  assert(b2nd_store_view(&raw, array, NULL, false, dest, 8, &reads, NULL) == 0 && reads == 2);
  assert(b2nd_to_cbuffer(dest, decoded, 16) == 0);
  for (int j = 0; j < 4; j++) assert(memcmp(decoded+j, rows[3-j], 4) == 0);
  raw.offset = 8;
  assert(b2nd_store_view(&raw, array, NULL, false, dest, 8, NULL, NULL) < 0);
  int16_t samples[] = {-3, 5, 7, -11};
  b2nd_view_t values = {.base=samples, .capacity=sizeof(samples), .offset=6, .ndim=1,
                        .dtype=B2ND_DTYPE_INT16, .itemsize=2, .shape={4}, .strides={-2}};
  flags = 1;
  assert(b2nd_store_view(&values, NULL, NULL, false, dest, 8, NULL, &flags) == 0 && flags == 0);
  assert(b2nd_to_cbuffer(dest, decoded, 16) == 0);
  for (int j = 0; j < 4; j++) assert(decoded[j] == samples[3-j]);
  assert(b2nd_cast_view(&values, B2ND_DTYPE_INT8, 1, samples, 4, NULL) < 0);
  int8_t narrow[4];
  assert(b2nd_cast_view(&values, B2ND_DTYPE_INT8, 1, narrow, 3, NULL) < 0);
  assert(b2nd_cast_view(&values, B2ND_DTYPE_INT8, 1, narrow, 4, NULL) == 0);
  for (int j = 0; j < 4; j++) assert(narrow[j] == samples[3-j]);
  double special[] = {NAN, INFINITY, -INFINITY, -1.75};
  values = (b2nd_view_t){.base=special, .capacity=sizeof(special), .ndim=1,
                          .dtype=B2ND_DTYPE_FLOAT64, .itemsize=8, .shape={4}, .strides={8}};
  int32_t ints[4];
  assert(b2nd_cast_view(&values, B2ND_DTYPE_INT32, 4, ints, sizeof(ints), &flags) == 0);
  assert(ints[0] == 0 && ints[1] == INT32_MAX && ints[2] == INT32_MIN && ints[3] == -1);
  assert(flags == B2ND_FP_INVALID);
  b2nd_free(dest);
  b2nd_schedule_free(schedule);
  b2nd_plan_free(plan);
  size_t decodes;
  b2nd_release_views(&input.as.source, 1, &decodes);
  assert(decodes == 4);
  assert(b2nd_plan_from_expr("x > 0", &spec, 1, NULL, NULL, &plan, &error) == 0);
  assert(b2nd_schedule_create(plan, &meta, 1, &options, &schedule, &error) == 0);
  int32_t payload[] = {101, 102, 103, 104}, selected[3];
  b2nd_view_t bindings[] = {view, {.base=payload, .capacity=sizeof(payload), .itemsize=4,
      .dtype=B2ND_DTYPE_BYTES, .ndim=1, .shape={4}, .strides={-4}, .offset=12}};
  b2nd_array_t *arrays[] = {array, NULL};
  shape[0] = 0;
  ctx = b2nd_create_ctx(&storage, 1, shape, chunks, blocks, "=i4", 0, NULL, 0);
  assert(ctx && b2nd_empty(ctx, &dest) == 0);
  b2nd_free_ctx(ctx);
  assert(b2nd_select_views(schedule, arrays, bindings, NULL, 1, NULL, false, dest, NULL, 0,
                           256, NULL, &error) == 0);
  assert(dest->nitems == 3 && b2nd_to_cbuffer(dest, selected, sizeof(selected)) == 0);
  assert(selected[0] == 104 && selected[1] == 103 && selected[2] == 102);
  b2nd_free(dest);
  b2nd_source_t reader;
  assert(b2nd_bind_views(&view, &array, 1, 8, &reader) == 0);
  ctx = b2nd_create_ctx(&storage, 1, shape, chunks, blocks, "=i4", 0, NULL, 0);
  assert(ctx && b2nd_empty(ctx, &dest) == 0);
  b2nd_free_ctx(ctx);
  assert(b2nd_select_views(schedule, NULL, bindings, &reader, 1, NULL, false, dest, NULL, 0,
                           256, NULL, &error) == 0);
  assert(dest->nitems == 3 && b2nd_to_cbuffer(dest, selected, sizeof(selected)) == 0);
  assert(selected[0] == 104 && selected[1] == 103 && selected[2] == 102);
  b2nd_free(dest);
  b2nd_schedule_free(schedule);
  meta.shape[0] = 2;
  assert(b2nd_schedule_create(plan, &meta, 1, &options, &schedule, &error) == 0);
  ctx = b2nd_create_ctx(&storage, 1, shape, chunks, blocks, "=i4", 0, NULL, 0);
  assert(ctx && b2nd_empty(ctx, &dest) == 0);
  b2nd_free_ctx(ctx);
  int64_t ids[] = {0, 0}, matches[2];
  const uint8_t candidates[] = {0, 1, 1, 0, 1, 1};
  int64_t projected[3];
  assert(b2nd_candidate_segments(candidates, 6, 5, 3, 11, NULL, 0) == 3);
  assert(b2nd_candidate_segments(candidates, 6, 5, 3, 11, projected, 3) == 3);
  assert(projected[0] == 1 && projected[1] == 2 && projected[2] == 3);
  assert(b2nd_candidate_segments(candidates, 5, 5, 3, 11, projected, 3) < 0);
  assert(b2nd_candidate_segments(candidates, 6, 5, 3, 11, projected, 2) < 0);
  assert(b2nd_candidate_segments(candidates, 6, 5, 0, 11, NULL, 0) < 0);
  b2nd_segments_t segments = {.ids=ids, .count=2, .length=1, .items=4};
  assert(b2nd_select_views(schedule, NULL, bindings, &reader, 1, &segments, false, dest, matches, 2,
                           256, NULL, &error) == B2ND_EXEC_ERR_INVALID_ARG);
  ids[1] = 2;
  assert(b2nd_select_views(schedule, NULL, bindings, &reader, 1, &segments, false, dest, matches, 2,
                           256, NULL, &error) == 0);
  assert(dest->nitems == 2 && b2nd_to_cbuffer(dest, selected, 8) == 0);
  assert(selected[0] == 104 && selected[1] == 102 && matches[0] == 0 && matches[1] == 2);
  b2nd_release_views(&reader, 1, &decodes);
  assert(decodes == 4);
  b2nd_free(dest);
  ctx = b2nd_create_ctx(&storage, 1, shape, chunks, blocks, "=i4", 0, NULL, 0);
  assert(ctx && b2nd_empty(ctx, &dest) == 0);
  b2nd_free_ctx(ctx);
  b2nd_exec_report_t sparse = B2ND_EXEC_REPORT_INITIALIZER;
  assert(b2nd_select_views(schedule, arrays, bindings, NULL, 1, &segments, false, dest, matches, 2,
                           16, &sparse, &error) == 0);
  assert(sparse.decodes == 2 && sparse.decode_bytes == 4 && sparse.decoded_bytes == 8);
  assert(dest->nitems == 2 && b2nd_to_cbuffer(dest, selected, 8) == 0);
  assert(selected[0] == 104 && selected[1] == 102 && matches[0] == 0 && matches[1] == 2);
  b2nd_free(dest);
  b2nd_schedule_free(schedule);
  b2nd_plan_free(plan);
  b2nd_free(array);
}

#if B2ND_EXEC_COMPLEX_REDUCTIONS_API >= 8
static void check_complex_reductions(void) {
  if (b2nd_exec_complex_reductions_api() < 9) return;
  _Alignas(16) double values[][2] = {{1, 1}, {3, 3}, {3, 3}, {1, 1}};
  b2nd_exec_input_meta_t meta = B2ND_EXEC_INPUT_META_INITIALIZER;
  meta.dtype = B2ND_DTYPE_COMPLEX128;
  meta.itemsize = 16;
  meta.ndim = 1;
  meta.shape[0] = 4;
  b2nd_operand_t input = TEST_OPERAND_INITIALIZER;
  input.kind = B2ND_OPERAND_VIEW;
  input.as.view.base = values;
  input.as.view.capacity = sizeof(values);
  input.as.view.strides[0] = 16;
  b2nd_exec_error_t error = B2ND_EXEC_ERROR_INITIALIZER;
  const b2nd_exec_op_t ops[] = {B2ND_OP_VAR, B2ND_OP_STD, B2ND_OP_MIN, B2ND_OP_MAX, B2ND_OP_ARGMAX,
                                B2ND_OP_ANY, B2ND_OP_ALL, B2ND_OP_SUM, B2ND_OP_PROD, B2ND_OP_ARGMIN};
  for (size_t i = 0; i < sizeof(ops)/sizeof(*ops); i++) {
    b2nd_exec_node_t nodes[] = {B2ND_EXEC_NODE_INITIALIZER, B2ND_EXEC_NODE_INITIALIZER};
    nodes[0].op = B2ND_OP_INPUT;
    nodes[0].dtype = meta.dtype;
    nodes[0].itemsize = 16;
    nodes[1].id = 1;
    nodes[1].op = ops[i];
    nodes[1].nargs = 1;
    if (ops[i] == B2ND_OP_ARGMIN) values[2][1] = NAN;
    b2nd_exec_graph_t graph = B2ND_EXEC_GRAPH_INITIALIZER;
    graph.nodes = nodes;
    graph.nnodes = 2;
    graph.ninputs = 1;
    graph.root = 1;
    b2nd_plan_t *plan = NULL;
    assert(b2nd_plan_from_graph(&graph, NULL, &plan, &error) == B2ND_EXEC_SUCCESS);
    b2nd_schedule_t *schedule = NULL;
    b2nd_schedule_options_t options = B2ND_SCHEDULE_OPTIONS_INITIALIZER;
    options.tile_items = 2;
    assert(b2nd_schedule_create(plan, &meta, 1, &options, &schedule, &error) == B2ND_EXEC_SUCCESS);
    _Alignas(16) union { double x[2]; int64_t index; uint8_t truth; } result = {{-1, -1}};
    b2nd_output_t out = TEST_OUTPUT_INITIALIZER;
    out.kind = B2ND_OUTPUT_VIEW;
    out.as.view.base = &result;
    out.as.view.capacity = sizeof(result);
    assert(b2nd_execute(schedule, &input, 1, &out, NULL, NULL, &error) == B2ND_EXEC_SUCCESS);
    switch (ops[i]) {
      case B2ND_OP_VAR: assert(result.x[0] == 2 && result.x[1] == -1); break;
      case B2ND_OP_STD: assert(result.x[0] == sqrt(2.0) && result.x[1] == -1); break;
      case B2ND_OP_MIN: assert(result.x[0] == 1 && result.x[1] == 1); break;
      case B2ND_OP_MAX: assert(result.x[0] == 3 && result.x[1] == 3); break;
      case B2ND_OP_ARGMAX: assert(result.index == 1); break;
      case B2ND_OP_ARGMIN: assert(result.index == 2); break;
      case B2ND_OP_SUM: assert(result.x[0] == 8 && result.x[1] == 8); break;
      case B2ND_OP_PROD: assert(result.x[0] == -36 && result.x[1] == 0); break;
      default: assert(result.truth == 1);
    }
    if (ops[i] == B2ND_OP_SUM) {
      _Alignas(16) double pair[3] = {13, 0, 0};
      out.as.view.base = pair;
      out.as.view.capacity = sizeof(pair);
      out.as.view.offset = 4;
      assert(b2nd_execute(schedule, &input, 1, &out, NULL, NULL, &error) != B2ND_EXEC_SUCCESS);
      out.as.view.offset = sizeof(double);
      assert(b2nd_execute(schedule, &input, 1, &out, NULL, NULL, &error) == B2ND_EXEC_SUCCESS);
      assert(pair[0] == 13 && pair[1] == 8 && pair[2] == 8);
    }
    b2nd_schedule_free(schedule);
    b2nd_plan_free(plan);
  }
}

static void check_accumulator_conversions(void) {
  /* Standalone, explicit two-lane tiles, including a partial final tile. */
  double values[][2] = {{1.5, 1}, {2.5, 2}, {3.5, 3}};
  b2nd_exec_input_meta_t meta = B2ND_EXEC_INPUT_META_INITIALIZER;
  meta.ndim = 1;
  meta.shape[0] = 3;
  b2nd_operand_t input = TEST_OPERAND_INITIALIZER;
  input.kind = B2ND_OPERAND_VIEW;
  input.as.view.base = values;
  input.as.view.capacity = sizeof(values);
  input.as.view.strides[0] = sizeof(values[0]);
  b2nd_exec_error_t error = B2ND_EXEC_ERROR_INITIALIZER;
  const struct {
    b2nd_exec_dtype_t source, acc;
    b2nd_exec_op_t op;
    size_t bytes;
    double re, im;
  } cases[] = {
    {B2ND_DTYPE_FLOAT64, B2ND_DTYPE_COMPLEX128, B2ND_OP_SUM, 16, 7.5, 0},
    {B2ND_DTYPE_COMPLEX128, B2ND_DTYPE_FLOAT64, B2ND_OP_MEAN, 8, 2.5, -1},
    {B2ND_DTYPE_COMPLEX128, B2ND_DTYPE_FLOAT64, B2ND_OP_VAR, 8, 16.0 / 3, -1},
    {B2ND_DTYPE_COMPLEX128, B2ND_DTYPE_INT8, B2ND_OP_VAR, 1, 16.0 / 3, -1},
    {B2ND_DTYPE_FLOAT64, B2ND_DTYPE_INT8, B2ND_OP_VAR, 1, 2.0 / 3, -1},
    {B2ND_DTYPE_FLOAT64, B2ND_DTYPE_BOOL, B2ND_OP_MEAN, 1, 1.0 / 3, -1},
  };
  for (size_t i = 0; i < sizeof(cases)/sizeof(*cases); ++i) {
    b2nd_exec_node_t nodes[] = {B2ND_EXEC_NODE_INITIALIZER, B2ND_EXEC_NODE_INITIALIZER};
    nodes[0].op = B2ND_OP_INPUT;
    nodes[0].dtype = meta.dtype = cases[i].source;
    nodes[0].itemsize = meta.itemsize = cases[i].source == B2ND_DTYPE_FLOAT64 ? 8 : 16;
    nodes[1].id = 1;
    nodes[1].op = cases[i].op;
    nodes[1].dtype = cases[i].acc;
    nodes[1].itemsize = cases[i].bytes;
    nodes[1].nargs = 1;
    b2nd_exec_graph_t graph = B2ND_EXEC_GRAPH_INITIALIZER;
    graph.nodes = nodes;
    graph.nnodes = 2;
    graph.ninputs = 1;
    graph.root = 1;
    b2nd_plan_t *plan = NULL;
    assert(b2nd_plan_from_graph(&graph, NULL, &plan, &error) == B2ND_EXEC_SUCCESS);
    b2nd_schedule_t *schedule = NULL;
    b2nd_schedule_options_t options = B2ND_SCHEDULE_OPTIONS_INITIALIZER;
    options.tile_items = 2;
    assert(b2nd_schedule_create(plan, &meta, 1, &options, &schedule, &error) == B2ND_EXEC_SUCCESS);
    _Alignas(16) double result[2] = {-1, -1};
    b2nd_output_t out = TEST_OUTPUT_INITIALIZER;
    out.kind = B2ND_OUTPUT_VIEW;
    out.as.view.base = result;
    out.as.view.capacity = sizeof(result);
    assert(b2nd_execute(schedule, &input, 1, &out, NULL, NULL, &error) == B2ND_EXEC_SUCCESS);
    assert(fabs(result[0] - cases[i].re) < 1e-14 && result[1] == cases[i].im);
    if (nodes[1].op == B2ND_OP_VAR) {
      b2nd_schedule_free(schedule);
      b2nd_plan_free(plan);
      nodes[1].array_statistics = true;
      nodes[1].ddof = 4;
      assert(b2nd_plan_from_graph(&graph, NULL, &plan, &error) == B2ND_EXEC_SUCCESS);
      b2nd_exec_report_t report = B2ND_EXEC_REPORT_INITIALIZER;
      assert(b2nd_schedule_create(plan, &meta, 1, &options, &schedule, &error) == B2ND_EXEC_SUCCESS);
      assert(b2nd_execute(schedule, &input, 1, &out, NULL, &report, &error) == B2ND_EXEC_SUCCESS);
      assert(report.invalid_dof && !report.empty_statistic);
      if (nodes[1].dtype == B2ND_DTYPE_INT8) assert(report.cast_flags);
      else assert(isinf(result[0]) && result[0] > 0);
      b2nd_schedule_free(schedule);
      meta.shape[0] = 0;
      assert(b2nd_schedule_create(plan, &meta, 1, &options, &schedule, &error) == B2ND_EXEC_SUCCESS);
      assert(b2nd_execute(schedule, &input, 1, &out, NULL, &report, &error) == B2ND_EXEC_SUCCESS);
      assert(report.invalid_dof && report.empty_statistic);
      if (nodes[1].dtype == B2ND_DTYPE_INT8) assert(report.cast_flags);
      else assert(isnan(result[0]));
      meta.shape[0] = 3;
    }
    b2nd_schedule_free(schedule);
    b2nd_plan_free(plan);
  }
  assert(values[0][0] == 1.5 && values[2][1] == 3);
}

static void check_map_boundaries(void) {
  enum { N = 1027 };
  _Alignas(16) float src[2 * N], dst[2 * N];
  _Alignas(16) double parts[2 * N];
  b2nd_exec_node_t nodes[] = {B2ND_EXEC_NODE_INITIALIZER, B2ND_EXEC_NODE_INITIALIZER};
  nodes[1].id = 1;
  nodes[1].op = B2ND_OP_FUNCTION;
  b2nd_exec_graph_t graph = B2ND_EXEC_GRAPH_INITIALIZER;
  graph.nodes = nodes;
  graph.nnodes = 2;
  graph.ninputs = graph.root = 1;
  b2nd_exec_error_t error = B2ND_EXEC_ERROR_INITIALIZER;
  const char *names[] = {"round16", "cround", "complex", "reciprocal", ""};
  for (int mode = 0; mode < 5; mode++) {
    bool c = mode == 1, cast = mode == 4, pair = mode == 2 || cast, inverse = mode == 3;
    b2nd_exec_input_meta_t meta = B2ND_EXEC_INPUT_META_INITIALIZER;
    meta.dtype = nodes[0].dtype = c ? B2ND_DTYPE_COMPLEX64 : B2ND_DTYPE_FLOAT32;
    meta.itemsize = nodes[0].itemsize = c ? 8 : 4;
    meta.ndim = 1;
    meta.shape[0] = N;
    strcpy(nodes[1].function, names[mode]);
    nodes[1].nargs = pair && !cast ? 2 : 1;
    if (cast) {
      nodes[1].op = B2ND_OP_CAST;
      nodes[1].dtype = B2ND_DTYPE_COMPLEX128;
      nodes[1].itemsize = 16;
    }
    b2nd_plan_t *plan = NULL;
    b2nd_schedule_t *schedule = NULL;
    assert(b2nd_plan_from_graph(&graph, NULL, &plan, &error) == 0);
    assert(b2nd_schedule_create(plan, &meta, 1, NULL, &schedule, &error) == 0);
    b2nd_operand_t input = TEST_OPERAND_INITIALIZER;
    input.kind = B2ND_OPERAND_VIEW;
    input.as.view.base = src;
    input.as.view.capacity = sizeof(src);
    input.as.view.strides[0] = meta.itemsize;
    b2nd_output_t output = TEST_OUTPUT_INITIALIZER;
    output.kind = B2ND_OUTPUT_VIEW;
    output.as.view.base = pair ? (void *)parts : (void *)dst;
    output.as.view.capacity = pair ? sizeof(parts) : sizeof(dst);
    output.as.view.strides[0] = pair ? 16 : meta.itemsize;
    float values[] = {c ? 2.5f : 2049.f, c ? -1.5f : -2051.f, -0.f, INFINITY, NAN};
    float expected[] = {c ? 2.f : 2048.f, c ? -2.f : -2052.f, -0.f, INFINITY, NAN};
    int count = N * (c + 1);
    for (int i = 0; i < count; i++) src[i] = values[i % 5];
    assert(b2nd_execute(schedule, &input, 1, &output, NULL, NULL, &error) == 0);
    for (int i = 0; i < count; i++) {
      double want = pair ? src[i] : inverse ? 1.f / src[i] : expected[i % 5];
      for (int j = 0; j <= (int)pair; j++) {
        double got = pair ? parts[2*i+j] : dst[i];
        if (cast && j) want = 0;
        assert(isnan(want) ? isnan(got) : (got == want && signbit(got) == signbit(want)));
      }
    }
    b2nd_schedule_free(schedule);
    b2nd_plan_free(plan);
    if (inverse || cast) nodes[1].nargs = 2;
    nodes[0].dtype = pair ? B2ND_DTYPE_COMPLEX64 : B2ND_DTYPE_FLOAT64;
    nodes[0].itemsize = 8;
    assert(b2nd_plan_from_graph(&graph, NULL, &plan, &error) != 0 && !plan);
  }
}

static void check_complex_exp(void) {
  if (b2nd_exec_complex_reductions_api() < 8) return;
  _Alignas(16) double values[2][3][2] = {{{0}}, {{0}, {0}, {1000}}};
  int64_t shape[2] = {2, 3};
  int32_t chunks[2] = {1, 2}, blocks[2] = {1, 1};
  blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
  cp.typesize = 16;
  blosc2_storage storage = BLOSC2_STORAGE_DEFAULTS;
  storage.cparams = &cp;
  b2nd_context_t *ctx = b2nd_create_ctx(&storage, 2, shape, chunks, blocks, "=c16", 0, NULL, 0);
  b2nd_array_t *array = NULL;
  assert(ctx && b2nd_from_cbuffer(ctx, &array, values, sizeof(values)) == 0);
  b2nd_free_ctx(ctx);
  b2nd_exec_input_meta_t meta = B2ND_EXEC_INPUT_META_INITIALIZER;
  meta.dtype = B2ND_DTYPE_COMPLEX128;
  meta.itemsize = 16;
  meta.ndim = 2;
  memcpy(meta.shape, shape, sizeof(shape));
  b2nd_exec_error_t error = B2ND_EXEC_ERROR_INITIALIZER;
  const b2nd_exec_op_t ops[] = {B2ND_OP_MEAN, B2ND_OP_CUMULATIVE_SUM, B2ND_OP_SUM, B2ND_OP_PROD};
  for (int i = -1; i < (b2nd_exec_complex_reductions_api() >= 9 ? 4 : 2); i++) {
    bool map = i < 0;
    bool scan = !map && ops[i] == B2ND_OP_CUMULATIVE_SUM;
    b2nd_exec_node_t nodes[] = {B2ND_EXEC_NODE_INITIALIZER, B2ND_EXEC_NODE_INITIALIZER,
                                B2ND_EXEC_NODE_INITIALIZER};
    nodes[0].op = B2ND_OP_INPUT;
    nodes[0].dtype = B2ND_DTYPE_COMPLEX128;
    nodes[0].itemsize = 16;
    nodes[1].id = 1;
    nodes[1].op = B2ND_OP_FUNCTION;
    memcpy(nodes[1].function, "exp", sizeof("exp"));
    nodes[1].nargs = 1;
    nodes[2].id = 2;
    nodes[2].op = map ? B2ND_OP_SUBTRACT : ops[i];
    nodes[2].nargs = map ? 2 : 1;
    nodes[2].args[0] = 1;
    nodes[2].has_axes = !map;
    nodes[2].naxes = map ? 0 : 1;
    nodes[2].axes[0] = 1;
    b2nd_exec_graph_t graph = B2ND_EXEC_GRAPH_INITIALIZER;
    graph.nodes = nodes;
    graph.nnodes = 3;
    graph.ninputs = 1;
    graph.root = 2;
    b2nd_plan_t *plan = NULL;
    assert(b2nd_plan_from_graph(&graph, NULL, &plan, &error) == B2ND_EXEC_SUCCESS);
    b2nd_schedule_t *schedule = NULL;
    b2nd_schedule_options_t options = B2ND_SCHEDULE_OPTIONS_INITIALIZER;
    options.tile_items = 1;
    assert(b2nd_schedule_create(plan, &meta, 1, &options, &schedule, &error) == B2ND_EXEC_SUCCESS);
    for (int stored = 0; stored < 2; stored++) {
      b2nd_operand_t input = TEST_OPERAND_INITIALIZER;
      input.kind = stored ? B2ND_OPERAND_ARRAY : B2ND_OPERAND_VIEW;
      if (stored) input.as.array = array;
      else {
        input.as.view.base = values;
        input.as.view.capacity = sizeof(values);
        input.as.view.strides[0] = 48;
        input.as.view.strides[1] = 16;
      }
      _Alignas(16) double actual[6][2];
      b2nd_output_t output = TEST_OUTPUT_INITIALIZER;
      output.kind = B2ND_OUTPUT_VIEW;
      output.as.view.base = actual;
      output.as.view.capacity = sizeof(actual);
      output.as.view.strides[0] = (scan || map) ? 48 : 16;
      output.as.view.strides[1] = 16;
      if (map && stored) {
        int32_t out_chunks[] = {2, 3}, out_blocks[] = {2, 2};
        ctx = b2nd_create_ctx(&storage, 2, shape, out_chunks, out_blocks, "=c16", 0, NULL, 0);
        output.kind = B2ND_OUTPUT_ARRAY;
        assert(ctx && b2nd_uninit(ctx, &output.as.array) == 0);
        b2nd_free_ctx(ctx);
      }
      b2nd_exec_report_t report = B2ND_EXEC_REPORT_INITIALIZER;
      b2nd_exec_status_t status = b2nd_execute(schedule, &input, 1, &output, NULL, &report, &error);
      if (status != B2ND_EXEC_SUCCESS) fprintf(stderr, "complex exp scan=%d stored=%d: %s\n", scan, stored, error.message);
      assert(status == B2ND_EXEC_SUCCESS);
      if (map) {
        if (stored) {
          assert(b2nd_to_cbuffer(output.as.array, actual, sizeof(actual)) == 0);
          b2nd_free(output.as.array);
        }
        assert(actual[0][0] == 1 && actual[5][0] == INFINITY && actual[5][1] == 0);
        assert(report.complex_map_ops == 0x28 && report.complex_map_flags == B2ND_FP_OVERFLOW);
        continue;
      }
      assert(actual[0][0] == (ops[i] == B2ND_OP_SUM ? 3 : 1) && actual[0][1] == 0);
      assert(report.complex_map_ops == 8 && report.complex_map_flags == B2ND_FP_OVERFLOW);
      if (scan) {
        assert(actual[1][0] == 2 && actual[2][0] == 3 && actual[4][0] == 2);
        assert(actual[5][0] == INFINITY && actual[5][1] == 0);
      } else if (ops[i] == B2ND_OP_SUM) {
        assert(actual[1][0] == INFINITY && actual[1][1] == 0);
      } else {
        assert(actual[1][0] == INFINITY && isnan(actual[1][1]));
      }
    }
    b2nd_schedule_free(schedule);
    b2nd_plan_free(plan);
  }
  b2nd_free(array);
}
#endif

#ifdef B2ND_MATMUL_INTEGER_API
static void check_integer_matmul(void) {
  int64_t shapes[][4] = {{2, 1, 3, 131}, {1, 3, 131, 5}, {2, 3, 3, 5}};
  int32_t chunks[][4] = {{1, 1, 2, 31}, {1, 2, 23, 3}, {2, 2, 3, 4}};
  int32_t blocks[][4] = {{1, 1, 2, 9}, {1, 1, 7, 2}, {1, 1, 2, 2}};
  uint16_t left[2*3*131], right[3*131*5], actual[2*3*3*5];
  for (size_t i = 0; i < sizeof(left) / sizeof(*left); ++i) left[i] = (uint16_t)(65000 + i);
  for (size_t i = 0; i < sizeof(right) / sizeof(*right); ++i) right[i] = (uint16_t)(7 - i);
  const void *inputs[] = {left, right};
  size_t lengths[] = {sizeof(left), sizeof(right)};
  blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
  cp.typesize = 2;
  blosc2_storage storage = {.cparams = &cp};
  b2nd_array_t *arrays[3];
  for (int i = 0; i < 3; ++i) {
    b2nd_context_t *ctx = b2nd_create_ctx(&storage, 4, shapes[i], chunks[i], blocks[i], "=u2", 0, NULL, 0);
    assert(ctx);
    if (i < 2) assert(b2nd_from_cbuffer(ctx, &arrays[i], inputs[i], lengths[i]) == 0);
    else assert(b2nd_uninit(ctx, &arrays[i]) == 0);
    b2nd_free_ctx(ctx);
  }
  assert(b2nd_matmul_integer(arrays[0], arrays[1], arrays[0]) < 0);
  assert(b2nd_matmul_integer(arrays[0], arrays[1], arrays[2]) == 0);
  assert(b2nd_to_cbuffer(arrays[2], actual, sizeof(actual)) == 0);
  for (int a = 0; a < 2; ++a) {
    for (int b = 0; b < 3; ++b) {
      for (int row = 0; row < 3; ++row) {
        for (int col = 0; col < 5; ++col) {
          uint64_t expected = 0;
          for (int k = 0; k < 131; ++k) {
            expected += (uint64_t)left[(a*3 + row)*131 + k] * right[(b*131 + k)*5 + col];
          }
          assert(actual[((a*3 + b)*3 + row)*5 + col] == (uint16_t)expected);
        }
      }
    }
  }
  for (int i = 0; i < 3; ++i) b2nd_free(arrays[i]);
}
#endif

#ifdef B2ND_GROUP_COUNTS_API
static void check_group_counts(void) {
  uint16_t key_data[] = {65535, 3, 65535, 7, 3}, groups[5];
  double value_data[] = {4, NAN, NAN, 5, NAN};
  int64_t counts[5], shape[] = {5};
  int32_t chunks[] = {2}, blocks[] = {1};
  blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
  blosc2_storage storage = {.cparams = &cp};
  cp.typesize = 2;
  b2nd_context_t *ctx = b2nd_create_ctx(&storage, 1, shape, chunks, blocks, "=u2", 0, NULL, 0);
  b2nd_array_t *keys = NULL, *values = NULL;
  assert(ctx && b2nd_from_cbuffer(ctx, &keys, key_data, sizeof(key_data)) == 0);
  b2nd_free_ctx(ctx);
  cp.typesize = 8;
  chunks[0] = 3;
  ctx = b2nd_create_ctx(&storage, 1, shape, chunks, blocks, "=f8", 0, NULL, 0);
  assert(ctx && b2nd_from_cbuffer(ctx, &values, value_data, sizeof(value_data)) == 0);
  b2nd_free_ctx(ctx);
  size_t found = 0;
  assert(b2nd_group_counts(keys, values, NULL, groups, counts, 5, &found, 1) < 0 && !found);
  assert(b2nd_group_counts(keys, values, NULL, groups, counts, 5, &found, 1024) == 0);
  assert(found == 3 && groups[0] == 3 && groups[1] == 7 && groups[2] == 65535);
  assert(counts[0] == 0 && counts[1] == 1 && counts[2] == 1);
  assert(b2nd_group_counts(keys, NULL, NULL, groups, counts, 5, &found, 1024) == 0);
  assert(found == 3 && counts[0] == 2 && counts[1] == 1 && counts[2] == 2);
  double reduced[5];
  assert(b2nd_group_sum_mean(keys, values, NULL, false, true, groups, reduced, 5, &found, 1) < 0 && !found);
  assert(b2nd_group_sum_mean(keys, values, NULL, false, true, groups, reduced, 5, &found, 1024) == 0);
  assert(found == 3 && isnan(reduced[0]) && reduced[1] == 5 && reduced[2] == 4);
  assert(b2nd_group_sum_mean(keys, values, NULL, true, true, groups, reduced, 5, &found, 1024) == 0);
  assert(isnan(reduced[0]) && reduced[1] == 5 && reduced[2] == 4);
  assert(b2nd_group_sum_mean(keys, values, NULL, false, false, groups, reduced, 5, &found, 1024) == 0);
  assert(isnan(reduced[0]) && reduced[1] == 5 && isnan(reduced[2]));
  cp.typesize = 1;
  ctx = b2nd_create_ctx(&storage, 1, shape, chunks, blocks, "|b1", 0, NULL, 0);
  uint8_t live_data[] = {0, 1, 0, 1, 0};
  b2nd_array_t *live = NULL;
  assert(ctx && b2nd_from_cbuffer(ctx, &live, live_data, sizeof(live_data)) == 0);
  b2nd_free_ctx(ctx);
  assert(b2nd_group_counts(keys, values, live, groups, counts, 5, &found, 1024) == 0);
  assert(found == 2 && groups[0] == 3 && groups[1] == 7 && counts[0] == 0 && counts[1] == 1);
  assert(b2nd_group_sum_mean(keys, values, live, false, true, groups, reduced, 5, &found, 1024) == 0);
  assert(found == 2 && groups[0] == 3 && groups[1] == 7 && isnan(reduced[0]) && reduced[1] == 5);
  b2nd_group_column inputs[] = {
    {.values = {.array = keys, .count = 5}, .kind = 'u', .width = 2},
    {.values = {.array = values, .count = 5}, .kind = 'f', .width = 8, .skip_nan = true},
  };
  b2nd_group_agg aggs[] = {{B2ND_GROUP_MEAN, 1}, {B2ND_GROUP_COUNT, 1},
                           {B2ND_GROUP_ARGMIN, 1}, {B2ND_GROUP_COLLECT, 1}};
  b2nd_group_request req = {.columns = inputs, .nkeys = 1, .ncolumns = 2, .aggs = aggs, .naggs = 1};
  b2nd_group_result grouped;
  assert(b2nd_group_reduce(&req, &grouped) == 0 && grouped.ngroups == 3);
  assert(!grouped.columns[1].valid[0] && ((double *)grouped.columns[1].data)[2] == 4);
  b2nd_group_free(&grouped);
  req.live.array = live;
  req.live.count = 5;
  req.naggs = 4;
  req.tile_rows = 2;
  req.decode_budget = 1;
  assert(b2nd_group_reduce(&req, &grouped) < 0 && !grouped.columns);
  req.decode_budget = 1024;
  assert(b2nd_group_reduce(&req, &grouped) == 0 && grouped.ngroups == 2);
  assert(((uint16_t *)grouped.columns[0].data)[0] == 3 && ((int64_t *)grouped.columns[2].data)[0] == 0);
  assert(((int64_t *)grouped.columns[3].data)[0] == -1 && ((int64_t *)grouped.columns[3].data)[1] == 1);
  assert(grouped.columns[4].offsets[1] == 0 && grouped.columns[4].offsets[2] == 1);
  assert(((double *)grouped.columns[4].data)[0] == 5);
  b2nd_group_free(&grouped);
  b2nd_free(live);
  b2nd_free(values);
  b2nd_free(keys);
}

static int first_bool_tile(void *ctx, size_t start, size_t count, void *dst, size_t bytes) {
  if (start || count != 2 || bytes != count) return BLOSC2_ERROR_DATA;
  memcpy(dst, ctx, count);
  return 0;
}

static void check_group_columns(void) {
  int64_t offsets[] = {0, 3, 4, 7, 8, 8, 8};
  uint8_t bytes[] = "a\0bxa\0bx";
  float keys[] = {0, NAN, -0.0f, NAN, 0, 0};
  int64_t values[] = {7, 1, 7, 5, 6, 8};
  uint8_t valid[] = {1, 1, 1, 0, 1, 1};
  b2nd_group_column cols[] = {
    {.values = {.data = bytes, .count = 8}, .offsets = {.data = offsets, .count = 7}, .kind = 'T', .width = 1},
    {.values = {.data = keys, .count = 6}, .kind = 'f', .width = 4, .skip_nan = true},
    {.values = {.data = values, .count = 6}, .valid = {.data = valid, .count = 6}, .kind = 'i', .width = 8}
  };
  b2nd_group_agg aggs[] = {{B2ND_GROUP_SUM, 2}, {B2ND_GROUP_ARGMAX, 2}, {B2ND_GROUP_SIZE, 0}};
  b2nd_group_request req = {.columns = cols, .nkeys = 2, .ncolumns = 3, .aggs = aggs,
                             .naggs = 3, .tile_rows = 1, .sort = 1};
  b2nd_group_result r;
  assert(b2nd_group_reduce(&req, &r) == 0 && r.ngroups == 3);
  assert(r.columns[0].offsets[1] == 0 && r.columns[0].offsets[2] == 3);
  assert(!memcmp(r.columns[0].data, bytes, 4) && isnan(((float *)r.columns[1].data)[2]));
  assert(((int64_t *)r.columns[2].data)[1] == 14 && ((int64_t *)r.columns[2].data)[2] == 1);
  assert(((int64_t *)r.columns[3].data)[0] == 5 && ((int64_t *)r.columns[3].data)[1] == 0);
  assert(((int64_t *)r.columns[4].data)[2] == 2);
  b2nd_group_free(&r);
  req.dropna = true;
  assert(b2nd_group_reduce(&req, &r) == 0 && r.ngroups == 2);
  b2nd_group_free(&r);
  uint8_t live[] = {0, 1, 1, 1, 1, 1};
  b2nd_group_agg ag[] = {{B2ND_GROUP_ARGMAX, 0}, {B2ND_GROUP_ARGMIN, 0}};
  b2nd_group_request one = {.columns = cols + 2, .ncolumns = 1, .aggs = ag, .naggs = 2,
                            .live = {.data = live, .count = 6}, .tile_rows = 2};
  assert(b2nd_group_reduce(&one, &r) == 0 && r.ngroups == 1);
  assert(((int64_t *)r.columns[0].data)[0] == 4 && ((int64_t *)r.columns[1].data)[0] == 0);
  b2nd_group_free(&r);
  memset(live, 0, sizeof(live));
  assert(b2nd_group_reduce(&one, &r) == 0 && r.ngroups == 0);
  b2nd_group_free(&r);
  one.sort = B2ND_GROUP_SIZE_DESC;
  assert(b2nd_group_reduce(&one, &r) < 0);
  one.nkeys = one.naggs = 1;
  one.aggs = aggs + 2;
  one.dropna = true;
  one.live = (b2nd_span_input){0};
  assert(b2nd_group_reduce(&one, &r) == 0 && r.ngroups == 4);
  const int64_t by_size[] = {7, 1, 6, 8};
  assert(!memcmp(r.columns[0].data, by_size, sizeof(by_size)));
  b2nd_group_free(&r);
  /* The second tile raises. A decisive Boolean must stop the read. */
  uint8_t bits[] = {0, 1};
  b2nd_group_column bools = {.values = {.count = 8, .read = first_bool_tile, .ctx = bits},
                              .width = 1, .kind = 'b'};
  one = (b2nd_group_request){.columns = &bools, .ncolumns = 1, .aggs = ag, .naggs = 1, .tile_rows = 2};
  ag[0].op = B2ND_GROUP_MAX;
  assert(b2nd_group_reduce(&one, &r) == 0 && *(uint8_t *)r.columns[0].data == 1);
  b2nd_group_free(&r);
  ag[0].op = B2ND_GROUP_MIN;
  assert(b2nd_group_reduce(&one, &r) == 0 && *(uint8_t *)r.columns[0].data == 0);
  b2nd_group_free(&r);
  bits[0] = 1;
  assert(b2nd_group_reduce(&one, &r) == BLOSC2_ERROR_DATA && !r.columns);
  offsets[3] = 100;
  assert(b2nd_group_reduce(&req, &r) < 0 && !r.columns);
  offsets[3] = 7;
  cols[2].valid.count = 4;
  assert(b2nd_group_reduce(&req, &r) < 0 && !r.columns);
}

static void check_parallel_group_sum_mean(void) {
  const size_t count = 131077, capacity = 65536;
  uint16_t *keys = malloc(count*2), *groups = malloc(capacity*2);
  double *values = malloc(count*8), *actual = malloc(capacity*8);
  double sums[3] = {0};
  size_t counts[3] = {0};
  assert(keys && groups && values && actual);
  for (size_t i = 0; i < count; ++i) {
    keys[i] = (uint16_t)(i % 3);
    /* Fractional values also check the reduction order across uneven jobs. */
    values[i] = i % 17 ? ((int)(i % 7) - 3) / 10.0 : NAN;
    if (!isnan(values[i])) { sums[keys[i]] += values[i]; counts[keys[i]]++; }
  }
  int64_t shape[] = {(int64_t)count};
  b2nd_array_t *arrays[2];
  for (int i = 0; i < 2; ++i) {
    int32_t chunks[] = {i ? 8191 : 4097}, blocks[] = {i ? 1023 : 257};
    blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
    blosc2_dparams dp = BLOSC2_DPARAMS_DEFAULTS;
    cp.nthreads = dp.nthreads = 4;
    cp.typesize = i ? 8 : 2;
    blosc2_storage storage = {.cparams=&cp, .dparams=&dp, .contiguous=true};
    b2nd_context_t *ctx = b2nd_create_ctx(&storage, 1, shape, chunks, blocks,
                                         i ? "=f8" : "=u2", 0, NULL, 0);
    assert(ctx && b2nd_from_cbuffer(ctx, &arrays[i], i ? (void *)values : (void *)keys,
                                   count * (i ? 8 : 2)) == 0);
    b2nd_free_ctx(ctx);
  }
  for (int mean = 0; mean < 2; ++mean) {
    size_t found = 0;
    assert(b2nd_group_sum_mean(arrays[0], arrays[1], NULL, mean != 0, true, groups, actual,
                              capacity, &found, 64*1024*1024) == 0);
    assert(found == 3);
    for (size_t i = 0; i < 3; ++i) assert(groups[i] == i && actual[i] == (mean ? sums[i]/counts[i] : sums[i]));
  }
  b2nd_free(arrays[0]); b2nd_free(arrays[1]);
  free(keys); free(groups); free(values); free(actual);
}
#endif

#ifdef B2ND_ARGSORT_ROWS_API
static void check_indexed_order(b2nd_array_t *source) {
  int64_t keys[2][3] = {{1, 2, 2}, {1, 2, 4}};
  int64_t ids[2][3] = {{1, 0, 2}, {5, 3, 4}};
  b2nd_array_t *values[2], *indices[2];
  int64_t shape = 3;
  int32_t chunk = 2, block = 1;
  blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
  cp.typesize = 8;
  blosc2_storage storage = {.cparams = &cp};
  b2nd_context_t *ctx = b2nd_create_ctx(&storage, 1, &shape, &chunk, &block, "=i8", 0, NULL, 0);
  for (int i = 0; i < 2; i++) {
    assert(ctx && b2nd_from_cbuffer(ctx, &values[i], keys[i], sizeof(keys[i])) == 0);
    assert(b2nd_from_cbuffer(ctx, &indices[i], ids[i], sizeof(ids[i])) == 0);
  }
  b2nd_free_ctx(ctx);
  size_t offset = 0, written = 0;
  b2nd_exec_dtype_t type = B2ND_DTYPE_FLOAT64;
  int64_t result[6], subset[] = {2, 3, 0, 5, 3};
  int64_t expected[] = {5, 1, 3, 2, 0, 4};
  assert(b2nd_argsort_indexed(source, values, indices, 2, B2ND_DTYPE_INT64, &offset, &type, 1,
                              NULL, 6, result, sizeof(result), &written, 1024) == 0);
  assert(written == 6 && !memcmp(expected, result, sizeof(result)));
  assert(b2nd_argsort_indexed(source, values, indices, 2, B2ND_DTYPE_INT64, &offset, &type, 1,
                              subset, 5, result, sizeof(result), &written, 1024) == 0);
  assert(written == 4 && result[0] == 5 && result[1] == 3 && result[2] == 2 && result[3] == 0);
  subset[1] = -1;
  assert(b2nd_argsort_indexed(source, values, indices, 2, B2ND_DTYPE_INT64, NULL, NULL, 0,
                              subset, 5, result, sizeof(result), &written, 1024) < 0);
  for (int i = 0; i < 2; i++) {
    b2nd_free(values[i]);
    b2nd_free(indices[i]);
  }
}

static int fail_index_read(void *ctx, size_t start, size_t n, void *out, size_t bytes) {
  (void)start; (void)n; (void)out; (void)bytes;
  ++*(int *)ctx;
  return BLOSC2_ERROR_DATA;
}

static void check_summaries(void) {
  float values[] = {7, NAN, 0, 9, NAN, NAN, 5, -1, 21, 100};
  uint8_t valid[] = {1, 0, 0, 0, 1, 1};
  uint8_t blocks[5*9], chunks[2*9], combined[9], mask[5];
  b2nd_summary_request_t q = {.values={.data=values,.count=10}, .valid={.data=valid,.count=6},
      .count=10, .dtype=B2ND_DTYPE_FLOAT32, .itemsize=4};
  b2nd_summary_level_t levels[] = {{2, blocks, sizeof(blocks)}, {5, chunks, sizeof(chunks)}};
  assert(b2nd_summarize(&q, levels, 2) == 0);
  assert(blocks[8] == 0 && blocks[17] == (B2ND_SUMMARY_EMPTY | B2ND_SUMMARY_ALL_NULL));
  assert(blocks[26] == (B2ND_SUMMARY_EMPTY | B2ND_SUMMARY_HAS_NAN));
  assert(chunks[8] == B2ND_SUMMARY_HAS_NAN && chunks[17] == B2ND_SUMMARY_HAS_NAN);
  assert(!memcmp(blocks+27, (float[]){-1,5}, 8));
  float value = 5;
  b2nd_index_range_t range = {.lower=&value, .upper=&value, .lower_inclusive=true, .upper_inclusive=true};
  q.prefix = (b2nd_span_input){.data=blocks, .count=5};
  assert(b2nd_summary_candidates(&q.prefix, q.dtype, 4, &range, mask, 5) == 0);
  assert(!memcmp(mask, (uint8_t[]){0,0,0,1,0}, 5));
  q.count = 9;
  q.prefix_len = 2;
  b2nd_summary_level_t full = {9, combined, sizeof(combined)};
  assert(b2nd_summarize(&q, &full, 1) == 0 && combined[8] == B2ND_SUMMARY_HAS_NAN);
  assert(!memcmp(combined, (float[]){-1,21}, 8));
  full.capacity--;
  assert(b2nd_summarize(&q, &full, 1) < 0);
  q.prefix_len = 0;
  q.valid = (b2nd_span_input){0};
  q.sentinel = values+1;
  full.capacity++;
  assert(b2nd_summarize(&q, &full, 1) == 0 && !combined[8]);
  assert(!memcmp(combined, (float[]){-1,21}, 8));
  double z[][2] = {{3,2}, {3,5}, {NAN,0}, {3,-1}};
  uint8_t pair[33];
  q = (b2nd_summary_request_t){.values={.data=z,.count=4}, .count=4,
      .dtype=B2ND_DTYPE_COMPLEX128, .itemsize=16};
  full = (b2nd_summary_level_t){4, pair, sizeof(pair)};
  assert(b2nd_summarize(&q, &full, 1) == 0 && pair[32] == B2ND_SUMMARY_HAS_NAN);
  assert(!memcmp(pair, (double[]){3,-1,3,5}, 32));
}

static void check_extended(void) {
#if !defined(_MSC_VER) && !defined(__STDC_NO_COMPLEX__)
  long double values[2][137] = {{1+LDBL_EPSILON, -1}, {2, -2}};
  long double result[2][138];
  b2nd_view_t v = {.base=values, .capacity=sizeof(values), .dtype=B2ND_DTYPE_BYTES,
                   .itemsize=sizeof(long double), .ndim=2, .shape={2,137},
                   .strides={sizeof(values[0]), sizeof(long double)}};
  b2nd_source_t src;
  assert(b2nd_bind_views(&v, NULL, 1, 0, &src) == 0);
  src.dtype = B2ND_SORT_LONGDOUBLE;
  b2nd_exec_node_t nodes[] = {B2ND_EXEC_NODE_INITIALIZER, B2ND_EXEC_NODE_INITIALIZER,
                              B2ND_EXEC_NODE_INITIALIZER};
  nodes[1].op = B2ND_OP_NEGATE;
  nodes[1].nargs = 1;
  nodes[2].op = B2ND_OP_SUM;
  nodes[2].nargs = 1;
  nodes[2].args[0] = 1;
  nodes[2].has_axes = true;
  nodes[2].axes[0] = 1;
  nodes[2].naxes = 1;
  unsigned flags;
  size_t bytes = 2*sizeof(long double);
  assert(b2nd_eval_extended(nodes,3,&src,1,src.dtype,NULL,result,bytes,&flags) == 0);
  assert(result[0][0] == -LDBL_EPSILON && result[0][1] == 0 && !flags);
  nodes[2].op = B2ND_OP_CUMULATIVE_SUM;
  nodes[2].include_initial = true;
  assert(b2nd_eval_extended(nodes,3,&src,1,src.dtype,NULL,result,sizeof(result),&flags) == 0);
  assert(result[0][0] == 0 && result[0][137] == -LDBL_EPSILON && result[1][1] == -2);
  assert(b2nd_eval_extended(nodes,3,&src,1,src.dtype,NULL,result,bytes,&flags) == B2ND_EXEC_ERR_INVALID_ARG);
  nodes[1].op = B2ND_OP_FUNCTION;
  strcpy(nodes[1].function, "sqrt");
  assert(b2nd_eval_extended(nodes,2,&src,1,src.dtype,NULL,result,sizeof(values),&flags) == 0);
  assert(isnan(result[0][1]));
  int64_t empty = 0, positions[2];
  int32_t chunks = 2, blocks = 1;
  blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
  cp.typesize = 8;
  blosc2_storage storage = {.cparams=&cp};
  b2nd_context_t *ctx = b2nd_create_ctx(&storage, 1, &empty, &chunks, &blocks, "=i8", 0, NULL, 0);
  b2nd_array_t *compact = NULL;
  assert(ctx && b2nd_empty(ctx, &compact) == 0);
  strcpy(nodes[1].function, "signbit");
  assert(b2nd_select_extended(nodes,2,&src,1,NULL,compact,&flags) == 0);
  assert(compact->nitems == 2 && b2nd_to_cbuffer(compact, positions, sizeof(positions)) == 0);
  assert(positions[0] == 1 && positions[1] == 138);
  b2nd_free(compact);
  b2nd_free_ctx(ctx);
  nodes[1].args[0] = 1;
  assert(b2nd_eval_extended(nodes,2,&src,1,src.dtype,NULL,result,sizeof(values),&flags) == B2ND_EXEC_ERR_INVALID_ARG);
  b2nd_release_views(&src,1,NULL);
#endif
}

static void check_utf8_compare(void) {
  uint8_t data[] = {'x',0,'y','a','a'};
  int64_t offsets[] = {0,3,3,4,5}, scalar[] = {0,1};
  uint8_t valid[] = {1,1,1,0}, mask[4];
  b2nd_group_column cols[2] = {
    {.kind='T', .width=1, .values={.data=data, .count=5}, .offsets={.data=offsets, .count=5},
     .valid={.data=valid, .count=4}},
    {.kind='T', .width=1, .values={.data="a", .count=1}, .offsets={.data=scalar, .count=2}}
  };
  assert(b2nd_compare_utf8(cols, 0, 4, B2ND_TEXT_EQ, mask, 4) == 0);
  assert(!memcmp(mask, (uint8_t[]){0,0,1,0}, 4));
  assert(b2nd_compare_utf8(cols, 1, 3, B2ND_TEXT_LT, mask, 3) == 0);
  assert(!memcmp(mask, (uint8_t[]){1,0,0}, 3));
  assert(b2nd_compare_utf8(cols, 0, 4, B2ND_TEXT_NE, mask, 3) < 0);
  assert(b2nd_isin(cols, true, NULL, mask, 4) == 0);
  assert(!memcmp(mask, (uint8_t[]){0,0,1,1}, 4));
  assert(b2nd_isin(cols, true, NULL, mask, 5) < 0);
  const int64_t selected[] = {3, 0, 1, 2, 0, -1};
  assert(b2nd_isin(cols, true, selected, mask, 4) == 0);
  assert(!memcmp(mask, (uint8_t[]){1,0,0,1}, 4));
  assert(b2nd_isin(cols, true, selected + 5, mask, 1) < 0);
  uint8_t live[] = {1,1,0,1};
  b2nd_group_agg count = {B2ND_GROUP_COUNT, 0};
  b2nd_group_request req = {.columns=cols, .ncolumns=1, .aggs=&count, .naggs=1, .tile_rows=2,
                            .live={.data=live, .count=4}};
  b2nd_group_result grouped;
  assert(b2nd_group_reduce(&req, &grouped) == 0);
  assert(grouped.ngroups == 1 && *(int64_t *)grouped.columns[0].data == 2);
  b2nd_group_free(&grouped);
  cols[0].sentinel = "";
  assert(b2nd_group_reduce(&req, &grouped) == 0);
  assert(grouped.ngroups == 1 && *(int64_t *)grouped.columns[0].data == 1);
  b2nd_group_free(&grouped);
  cols[0].sentinel = NULL;
  count.op = B2ND_GROUP_MIN;
  assert(b2nd_group_reduce(&req, &grouped) < 0);
  double input[] = {-0.0, NAN, 2.0, 4.0}, set[] = {0.0, 0.0, NAN, 4.0};
  b2nd_group_column numeric[2] = {
    {.kind='f', .width=8, .values={.data=input, .count=4}},
    {.kind='f', .width=8, .values={.data=set, .count=4}}
  };
  assert(b2nd_isin(numeric, false, NULL, mask, 4) == 0);
  assert(!memcmp(mask, (uint8_t[]){1,0,0,1}, 4));
  numeric[1].width = 4;
  assert(b2nd_isin(numeric, false, NULL, mask, 4) < 0);
  const char *names[] = {"words"};
  size_t tiles;
  b2nd_utf8_eval_t formula = {.names=names, .ninputs=1, .expression="startswith(words, 'a')",
    .columns=cols, .rows=4, .scratch_bytes=16, .dtype=B2ND_DTYPE_BOOL, .output=mask, .output_bytes=4};
  assert(b2nd_eval_utf8(&formula, &tiles) == 0 && tiles == 4);
  assert(!memcmp(mask, (uint8_t[]){0,0,1,0}, 4));
  formula.output_bytes = 3;
  assert(b2nd_eval_utf8(&formula, &tiles) < 0 && tiles == 0);
  data[0] = 0xff;
  formula.output_bytes = 4;
  assert(b2nd_eval_utf8(&formula, NULL) == BLOSC2_ERROR_DATA);
  data[0] = 'x';
  blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
  blosc2_storage storage = {.cparams=&cp};
  int32_t chunk = 3, block = 2;
  for (int i = 0; i < 2; ++i) {
    cp.typesize = i ? 1 : 8;
    int64_t n = i ? 1 : 6;
    b2nd_context_t *ctx = b2nd_create_ctx(&storage, 1, &n, &chunk, &block, i ? "|u1" : "=i8", 0, NULL, 0);
    assert(ctx && b2nd_zeros(ctx, i ? &formula.data : &formula.offsets) == 0);
    b2nd_free_ctx(ctx);
  }
  formula.expression = "upper(words) + '!'";
  formula.dtype = B2ND_DTYPE_STRING;
  assert(b2nd_eval_utf8(&formula, &tiles) == 0 && tiles == 4);
  uint8_t bytes[6];
  int64_t starts[6];
  assert(b2nd_to_cbuffer(formula.data, bytes, 6) == 0 && !memcmp(bytes, "X!!A!!", 6));
  assert(b2nd_to_cbuffer(formula.offsets, starts, sizeof(starts)) == 0);
  assert(!memcmp(starts, (int64_t[]){0,2,3,5,6,6}, sizeof(starts)));
  b2nd_free(formula.offsets);
  b2nd_free(formula.data);
  size_t units;
  uint32_t text[8];
  assert(b2nd_unpack_utf8(cols, 1, NULL, 0, &units, false) == 0 && units == 3);
  assert(b2nd_unpack_utf8(cols, 2, text, sizeof(text), &units, false) < 0);
  units = 2;
  assert(b2nd_unpack_utf8(cols, 2, text, sizeof(text), &units, false) == 0);
  assert(!memcmp(text, (uint32_t[]){'x',0,0,0,'a',0,'a',0}, sizeof(text)));
  b2nd_group_result vocab;
  int64_t codes[4];
  assert(b2nd_factorize_utf8(cols, 0, 4, codes, 3, &vocab, NULL) < 0);
  assert(b2nd_factorize_utf8(cols, 0, 4, codes, 4, &vocab, NULL) == 0);
  assert(vocab.ngroups == 3 && !memcmp(codes, (int64_t[]){2,0,1,3}, sizeof(codes)));
  assert(vocab.columns[0].offsets[3] == 4 && !memcmp(vocab.columns[0].data, "ax\0y", 4));
  b2nd_group_free(&vocab);
  cols->valid = (b2nd_span_input){0};
  cols->sentinel = "a";
  cols->sentinel_size = 1;
  assert(b2nd_factorize_utf8(cols, 0, 4, codes, 4, &vocab, NULL) == 0);
  assert(vocab.ngroups == 3 && !memcmp(codes, (int64_t[]){1,0,2,2}, sizeof(codes)));
  b2nd_group_free(&vocab);
  cols->sentinel = NULL;
  b2nd_utf8_dict *history = NULL;
  assert(b2nd_factorize_utf8(cols, 1, 2, codes, 2, &vocab, &history) == 0);
  assert(vocab.ngroups == 2 && codes[0] == 0 && codes[1] == 1);
  b2nd_group_free(&vocab);
  assert(b2nd_factorize_utf8(cols, 0, 4, codes, 4, &vocab, &history) == 0);
  assert(vocab.ngroups == 1 && !memcmp(codes, (int64_t[]){2,0,1,1}, sizeof(codes)));
  b2nd_group_free(&vocab);
  b2nd_utf8_dict_free(history);
  scalar[1] = 2;
  assert(b2nd_compare_utf8(cols, 0, 4, B2ND_TEXT_EQ, mask, 4) == BLOSC2_ERROR_DATA);
}

static void check_index_lookup(void) {
  int32_t packed[] = {-3, 5, 7};
  assert(b2nd_index_quantize(packed, 3, B2ND_DTYPE_INT32, 2) == 0);
  assert(packed[0] == -4 && packed[1] == 4 && packed[2] == 4);
  assert(b2nd_index_quantize(packed, 3, B2ND_DTYPE_INT32, 9) < 0);
  double fp[] = {-2, -0., 0., INFINITY, NAN};
  assert(b2nd_index_quantize(fp, 5, B2ND_DTYPE_FLOAT64, 4) == 0);
  assert(fp[0] < -2 && fp[1] == fp[2] && isinf(fp[3]) && isnan(fp[4]));
  float keys[] = {1, 2, 4, NAN, 0, 3, 5, 6, 8, 9};
  uint8_t ids[] = {3, 2, 0, 1, 3, 2, 0, 1, 1, 0};
  float bounds[][2] = {{1,4}, {0,6}, {8,9}};
  float segments[][2] = {{1,2}, {4,4}, {0,3}, {5,6}, {8,9}};
  float lower = 2, upper = 6;
  b2nd_index_source_t run = {.keys={.data=keys,.count=10}, .ids={.data=ids,.count=10},
      .chunks={.data=bounds,.count=3}, .segments={.data=segments,.count=5},
      .chunk_len=4, .segment_len=2, .id_width=1};
  b2nd_index_query_t q = {.runs=&run, .nruns=1, .local=true, .workers=4,
      .dtype=B2ND_DTYPE_FLOAT32, .itemsize=4, .range={.lower=&lower,.upper=&upper,.lower_inclusive=true}};
  b2nd_index_result_t out;
  assert(b2nd_index_lookup(&q, &out) == 0 && out.count == 4 && out.candidate_chunks == 2);
  assert(out.candidate_segments == 4 && !memcmp(out.positions, (int64_t[]){0,2,4,6}, 32));
  b2nd_index_free(&out);
  q.range.upper = NULL;
  assert(b2nd_index_lookup(&q, &out) == 0 && out.count == 7 && out.positions[6] == 9);
  b2nd_index_free(&out);
  q.local = false;
  q.buckets = 4;
  q.lossy_bits = 3;
  assert(b2nd_index_quantize(keys, 10, q.dtype, q.lossy_bits) == 0);
  assert(b2nd_index_lookup(&q, &out) == 0 && out.count == 12);
  assert(!memcmp(out.mask, (uint8_t[]){1,0,1,0, 1,1,1,0, 1,1,0,0}, 12));
  b2nd_index_free(&out);
  ids[2] = 4;
  assert(b2nd_index_lookup(&q, &out) < 0 && !out.mask);
  int calls = 0;
  run.keys = (b2nd_span_input){.count=10, .read=fail_index_read, .ctx=&calls};
  lower = 25;
  assert(b2nd_index_lookup(&q, &out) == 0 && !calls && !out.candidate_chunks);
  b2nd_index_free(&out);
  lower = 2;
  assert(b2nd_index_lookup(&q, &out) == BLOSC2_ERROR_DATA && calls == 1 && !out.mask);
  run.segments.count--;
  assert(b2nd_index_lookup(&q, &out) == BLOSC2_ERROR_INVALID_PARAM && calls == 1);
}

static void check_index_runs(void) {
  float a[] = {2, NAN, 0, 0}, b[] = {-0.0f, 1, NAN}, result[7];
  int64_t ids[7], ai[] = {7, 5, 6, 2}, bi[] = {3, 10, 4};
  b2nd_index_run_t left = {.keys={.base=a, .capacity=sizeof(a), .ndim=1, .shape={4},
      .itemsize=4, .dtype=B2ND_DTYPE_FLOAT32, .strides={4}}, .positions=ai};
  assert(b2nd_order_run(&left, 0, 1, result, ids, 4) == 1);
  assert(!memcmp(ids, (int64_t[]){2,6,7,5}, 32) && isnan(result[3]));
  memcpy(a, result, sizeof(a));
  memcpy(ai, ids, sizeof(ai));
  b2nd_array_t *runs[6];
  const void *sources[] = {a, ai, b, bi, NULL, NULL};
  for (int i = 0; i < 6; i++) {
    int64_t count = i < 2 ? 4 : i < 4 ? 3 : 7;
    int32_t chunk = i < 4 ? 3 : 2, block = 2;
    blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
    cp.typesize = i%2 ? 8 : 4;
    blosc2_storage storage = {.cparams=&cp};
    b2nd_context_t *ctx = b2nd_create_ctx(&storage, 1, &count, &chunk, &block, i%2 ? "=i8" : "=f4", 0, NULL, 0);
    assert(ctx);
    if (i < 4) assert(b2nd_from_cbuffer(ctx, &runs[i], sources[i], count*cp.typesize) == 0);
    else assert(b2nd_empty(ctx, &runs[i]) == 0);
    b2nd_free_ctx(ctx);
  }
  assert(b2nd_merge_index_runs(runs[0], runs[1], runs[2], runs[3], B2ND_DTYPE_FLOAT32, runs[0], runs[5]) < 0);
  assert(b2nd_merge_index_runs(runs[0], runs[1], runs[2], runs[3], B2ND_DTYPE_FLOAT32, runs[4], runs[5]) == 0);
  assert(b2nd_to_cbuffer(runs[4], result, sizeof(result)) == 0 && b2nd_to_cbuffer(runs[5], ids, sizeof(ids)) == 0);
  assert(!memcmp(ids, (int64_t[]){2,3,6,10,7,4,5}, 56) && isnan(result[5]) && isnan(result[6]));
  for (int i = 0; i < 6; i++) b2nd_free(runs[i]);
  assert(b2nd_order_run(&left, 0, 1, a, ids, 4) < 0);
  left.positions = NULL;
  assert(b2nd_order_run(&left, INT64_MAX, 1, result, ids, 4) < 0);

  enum { n = 70001 };
  int32_t *data = malloc(n*4), *sorted = malloc(n*4);
  int64_t *order = malloc(n*8);
  assert(data && sorted && order);
  for (int i = 0; i < n; ++i) data[i] = (i*7919) % 31;
  left.keys = (b2nd_view_t){.base=data, .capacity=n*4, .ndim=1, .shape={n}, .strides={4},
                            .dtype=B2ND_DTYPE_INT32, .itemsize=4};
  assert(b2nd_order_run(&left, 7, 4, sorted, order, n) == 4);
  for (int i = 0; i < n; ++i) {
    assert(order[i] >= 7 && order[i] < n+7 && sorted[i] == data[order[i]-7]);
    if (i) assert(sorted[i-1] < sorted[i] || (sorted[i-1] == sorted[i] && order[i-1] < order[i]));
  }
  free(data); free(sorted); free(order);
}

static void check_argsort_views(void) {
  const long double extended[] = {1+LDBL_EPSILON, 1, NAN, -0.0L, 0.0L, -LDBL_MIN};
  b2nd_view_t wide = {.base=extended, .capacity=sizeof(extended), .ndim=1, .shape={6},
      .strides={sizeof(long double)}, .dtype=B2ND_SORT_LONGDOUBLE, .itemsize=sizeof(long double)};
  int64_t result[6];
  assert(b2nd_argsort_views(&wide, NULL, 1, result, sizeof(result), 96) == 0);
  assert(!memcmp(result, (int64_t[]){5,3,4,1,0,2}, sizeof(result)));
  assert(b2nd_argsort_views(&wide, (uint8_t[]){1}, 1, result, sizeof(result), 96) == 0);
  assert(!memcmp(result, (int64_t[]){0,1,3,4,5,2}, sizeof(result)));
  const char names[6][2] = {"a", "b", "b", "b", "b", "a"};
  const double values[] = {2, NAN, -0.0, 3, 0.0, 4};
  b2nd_view_t keys[] = {
    {.base=names, .capacity=sizeof(names), .ndim=1, .shape={6}, .strides={2},
     .dtype=B2ND_DTYPE_BYTES, .itemsize=2},
    {.base=values, .capacity=sizeof(values), .ndim=1, .shape={6}, .strides={8},
     .dtype=B2ND_DTYPE_FLOAT64, .itemsize=8}
  };
  int64_t actual[6], expected[] = {3, 2, 4, 1, 5, 0};
  const uint8_t descending[] = {1, 1};
  assert(b2nd_argsort_views(keys, descending, 2, actual, sizeof(actual), 96) == 0);
  assert(memcmp(expected, actual, sizeof(actual)) == 0);
  assert(b2nd_argsort_views(keys, NULL, 2, actual, sizeof(actual), 95) < 0);
  keys[1].capacity--;
  assert(b2nd_argsort_views(keys, NULL, 2, actual, sizeof(actual), 96) < 0);
  assert(memcmp(expected, actual, sizeof(actual)) == 0);
  keys[0].shape[0] = keys[1].shape[0] = 0;
  assert(b2nd_argsort_views(keys, NULL, 2, NULL, 0, 0) == 0);

  const int32_t records[][2] = {{1,3},{1,1},{1,1},{0,1},{2,1},{0,0}};
  b2nd_view_t reversed = {.base=records, .capacity=sizeof(records), .offset=40,
                          .itemsize=8, .ndim=2, .shape={2,3}, .strides={-24,-8}};
  size_t offsets[] = {0, 4};
  b2nd_exec_dtype_t types[] = {B2ND_DTYPE_INT32, B2ND_DTYPE_INT32};
  assert(b2nd_argsort_records(&reversed, offsets, types, 2, actual, sizeof(actual), 60) == 0);
  assert(!memcmp(actual, (int64_t[]){0,2,1,0,1,2}, sizeof(actual)));
  assert(b2nd_argsort_records(&reversed, offsets, types, 2, actual, sizeof(actual), 59) < 0);
  assert(b2nd_argsort_records(&reversed, offsets, types, 2, actual, sizeof(actual)-1, 60) < 0);
  offsets[1] = 5;
  assert(b2nd_argsort_records(&reversed, offsets, types, 2, actual, sizeof(actual), 60) < 0);
  reversed.offset = 39;
  assert(b2nd_argsort_records(&reversed, offsets, types, 1, actual, sizeof(actual), 60) < 0);
}

static void check_argsort_parallel_rows(void) {
  enum { rows = 129, cols = 257 };
  int64_t shape[] = {rows, cols};
  int32_t chunks[] = {31, 57}, blocks[] = {7, 13};
  int16_t *values = malloc(rows * cols * sizeof(*values));
  int64_t *order = malloc(rows * cols * sizeof(*order));
  assert(values && order);
  for (int i = 0; i < rows * cols; ++i) values[i] = (int16_t)(i * 13 % 101 - 50);
  blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
  blosc2_dparams dp = BLOSC2_DPARAMS_DEFAULTS;
  dp.nthreads = 4;
  cp.typesize = 2;
  blosc2_storage storage = {.cparams = &cp, .dparams = &dp};
  b2nd_context_t *ctx = b2nd_create_ctx(&storage, 2, shape, chunks, blocks, "=i2", 0, NULL, 0);
  b2nd_array_t *src = NULL, *out = NULL;
  assert(ctx && b2nd_from_cbuffer(ctx, &src, values, rows*cols*2) == 0);
  b2nd_free_ctx(ctx);
  chunks[0] = 128;
  chunks[1] = cols;
  cp.typesize = 8;
  ctx = b2nd_create_ctx(&storage, 2, shape, chunks, blocks, "=i8", 0, NULL, 0);
  assert(ctx && b2nd_empty(ctx, &out) == 0);
  b2nd_free_ctx(ctx);
  assert(b2nd_argsort_rows(src, B2ND_DTYPE_INT16, out, 1 << 20) == 0);
  assert(b2nd_to_cbuffer(out, order, rows * cols * 8) == 0);
  for (int r = 0; r < rows; ++r) {
    for (int c = 0; c < cols; ++c) {
      int64_t pos = order[r * cols + c];
      assert(0 <= pos && pos < cols);
      if (c) {
        int64_t prev = order[r * cols + c - 1];
        int x = values[r * cols + prev], y = values[r * cols + pos];
        assert(x < y || (x == y && prev < pos));
      }
    }
  }
  b2nd_free(out);
  b2nd_free(src);
  free(order);
  free(values);
}

static void check_argsort_rows(void) {
  double values[] = {3, NAN, 3, -0.0, 0.0, 9, 3, NAN, 3, NAN};
  const int64_t expected[] = {3, 4, 0, 2, 1, 1, 3, 0, 2, 4};
  int64_t actual[10], shape[] = {2, 5};
  int32_t chunks[] = {1, 2}, blocks[] = {1, 1};
  blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
  cp.typesize = 8;
  blosc2_storage storage = {.cparams = &cp};
  b2nd_context_t *ctx = b2nd_create_ctx(&storage, 2, shape, chunks, blocks, "=f8", 0, NULL, 0);
  b2nd_array_t *src = NULL, *out = NULL;
  assert(ctx && b2nd_from_cbuffer(ctx, &src, values, sizeof(values)) == 0);
  b2nd_free_ctx(ctx);
  chunks[0] = 2;
  chunks[1] = 3;
  ctx = b2nd_create_ctx(&storage, 2, shape, chunks, blocks, "=i8", 0, NULL, 0);
  assert(ctx && b2nd_empty(ctx, &out) == 0);
  b2nd_free_ctx(ctx);
  assert(b2nd_argsort_rows(src, B2ND_DTYPE_FLOAT64, out, 1) < 0);
  assert(b2nd_argsort_rows(src, B2ND_DTYPE_FLOAT64, out, 1024) == 0);
  assert(b2nd_to_cbuffer(out, actual, sizeof(actual)) == 0);
  assert(memcmp(expected, actual, sizeof(expected)) == 0);
  size_t offsets[] = {0, 0};
  b2nd_exec_dtype_t types[] = {B2ND_SORT_ISNAN64, B2ND_DTYPE_FLOAT64};
  for (size_t budget = 144; budget <= 1024; budget *= 2) {
    assert(b2nd_argsort_rows_by(src, offsets, types, 2, out, budget) == 0);
    assert(b2nd_to_cbuffer(out, actual, sizeof(actual)) == 0);
    assert(memcmp(expected, actual, sizeof(expected)) == 0);
  }
  offsets[1] = 1;
  assert(b2nd_argsort_rows_by(src, offsets, types, 2, out, 1024) < 0);
  b2nd_free(out);
  b2nd_free(src);
}
#endif


static void check_reader_stripe(void) {
  int64_t shape[] = {7, 11}, start[] = {6, 10}, step[] = {-1, -2}, length[] = {7, 6};
  int32_t chunks[] = {3, 4}, blocks[] = {2, 3};
  int16_t values[77], got[42];
  size_t indices[42];
  for (size_t i = 0; i < 77; ++i) values[i] = (int16_t)i;
  for (size_t i = 0; i < 42; ++i) indices[i] = i;
  blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
  cp.typesize = 2;
  blosc2_storage storage = {.cparams = &cp};
  b2nd_context_t *ctx = b2nd_create_ctx(&storage, 2, shape, chunks, blocks, "=i2", 0, NULL, 0);
  b2nd_array_t *array = NULL;
  assert(ctx && b2nd_from_cbuffer(ctx, &array, values, sizeof(values)) == 0);
  size_t budgets[] = {(size_t)array->sc->chunksize, 3 * (size_t)array->sc->chunksize};
  for (size_t b = 0; b < 2; ++b) {
    b2nd_field_reader_t *reader = NULL;
    assert(b2nd_field_reader_open(array, 0, 2, budgets[b], &reader) == 0);
    assert(b2nd_field_reader_select(reader, start, step, length) == 0);
    assert(b2nd_field_reader_read(reader, indices, 42, got, sizeof(got)) == 0);
    for (size_t i = 0; i < 42; ++i) assert(got[i] == values[(6 - i/6)*11 + 10 - 2*(i%6)]);
    if (b) assert(b2nd_field_reader_decodes(reader) == 9);
    else assert(b2nd_field_reader_decodes(reader) > 9);
    b2nd_field_reader_free(reader);
  }
  /* Start partway through a block and cross padded block and chunk edges. */
  int64_t extent[] = {6, 7};
  int32_t tile[] = {5, 7};
  b2nd_context_t *out_ctx = b2nd_create_ctx(&storage, 2, extent, tile, blocks, "=i2", 0, NULL, 0);
  b2nd_array_t *out = NULL;
  assert(out_ctx && b2nd_empty(out_ctx, &out) == 0);
  for (int transpose = 0; transpose < 2; ++transpose) {
    b2nd_view_t v = {.offset=transpose ? 2 : 26, .dtype=B2ND_DTYPE_BYTES, .itemsize=2, .ndim=2,
                     .shape={6, 7}, .strides={transpose ? 2 : 22, transpose ? 22 : 2}};
    assert(b2nd_store_view(&v, array, NULL, false, out, budgets[0], NULL, NULL) == 0);
    assert(b2nd_to_cbuffer(out, got, sizeof(got)) == 0);
    for (int i = 0; i < 6; i++) for (int j = 0; j < 7; j++)
      assert(got[i*7 + j] == values[transpose ? 1 + i + 11*j : 13 + 11*i + j]);
  }
  b2nd_free(out);
  b2nd_free_ctx(out_ctx);
  b2nd_free(array);
  b2nd_free_ctx(ctx);
}


static void check_random_sample(void) {
  const uint64_t states[] = {
    UINT64_C(0x0123456789abcdef), UINT64_C(0x0123456789abcdef),
    UINT64_C(0xfedcba9876543211), UINT64_C(0xfedcba9876543210),
    UINT64_C(0x0123456789abcdef), UINT64_C(0x0123456789abcdef),
    UINT64_C(0xfedcba9876543211), UINT64_C(0xfedcba9876543210)
  };
  const double uniform[] = {0x1.043e21a2ec5a2p-2, 0x1.9ece60bb8e7c0p-5, 0x1.7993926107ff8p-4,
                            0x1.3dba8544c1bb8p-4, 0x1.775cc36802710p-1};
  const int32_t integers[] = {71, 20, 85, -2, -1};
  const double normal[] = {0x1.02ef336a2de2dp-5, -0x1.0473769c0771ap+0, 0x1.927a2477fd860p-1,
                           -0x1.09297f72b189bp-1, -0x1.e8c1e152786a9p-1};
  const float normal32[] = {0x1.64d0aep-1f, 0x1.65a9b2p-2f, -0x1.14d6a0p+1f,
                            -0x1.52cde2p-6f, 0x1.1968d0p-4f};
  int64_t shape = 9;
  int32_t chunks = 5, blocks = 3;
  for (int kind = 1; kind <= 4; ++kind) {
    blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
    cp.typesize = (kind == 2 || kind == 4) ? 4 : 8;
    cp.nthreads = 4;
    blosc2_storage storage = {.cparams = &cp};
    b2nd_context_t *ctx = b2nd_create_ctx(&storage, 1, &shape, &chunks, &blocks,
                                         kind == 2 ? "=i4" : kind == 4 ? "=f4" : "=f8", 0, NULL, 0);
    b2nd_array_t *array = NULL;
    assert(ctx && b2nd_empty(ctx, &array) == 0);
    b2nd_random_options options = {sizeof(options), (b2nd_random_kind)kind, 1, 2, UINT32_MAX-6, 106, false};
    if (kind == 4) { options.location = 0; options.scale = 1; }
    assert(b2nd_random_sample(array, states, 1, &options) < 0);
    assert(b2nd_random_sample(array, states, 2, &options) == 0);
    if (kind == 4) {
      float got[9];
      assert(b2nd_to_cbuffer(array, got, sizeof(got)) == 0);
      for (int i = 0; i < 9; ++i) assert(got[i] == normal32[i%5]);
    } else if (kind != 2) {
      double got[9];
      assert(b2nd_to_cbuffer(array, got, sizeof(got)) == 0);
      for (int i = 0; i < 9; ++i) assert(got[i] == 1 + 2*(kind == 1 ? uniform[i%5] : normal[i%5]));
    } else {
      int32_t got[9];
      assert(b2nd_to_cbuffer(array, got, sizeof(got)) == 0);
      for (int i = 0; i < 9; ++i) assert(got[i] == integers[i%5]);
      options.range = UINT64_MAX;
      assert(b2nd_random_sample(array, states, 2, &options) < 0);
    }
    b2nd_free(array);
    b2nd_free_ctx(ctx);
  }
}

static void check_seeded_sampling(void) {
  const uint32_t word = 42;
  b2nd_random_seed seed = {.words=&word, .nwords=1};
  b2nd_distribution d = {.options={.struct_size=sizeof(b2nd_random_options),
      .kind=B2ND_RANDOM_POISSON, .location=7}};
  int64_t shape = 7, values[7];
  int32_t chunks = 4, blocks = 3;
  blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
  cp.typesize = 8;
  cp.nthreads = 2;
  blosc2_storage storage = {.cparams=&cp};
  b2nd_context_t *ctx = b2nd_create_ctx(&storage, 1, &shape, &chunks, &blocks, "=i8", 0, NULL, 0);
  b2nd_array_t *array = NULL;
  assert(ctx && b2nd_empty(ctx, &array) == 0);
  const int64_t expected[2][7] = {{5,5,11,4,8,3,5}, {8,5,9,4,5,5,6}};
  assert(b2nd_random_check(&d, 'i', sizeof(int64_t)) == 0);
  for (int i = 0; i < 2; i++) {
    assert(b2nd_random_generate(array, &seed, &d) == 0);
    assert(b2nd_to_cbuffer(array, values, sizeof(values)) == 0);
    assert(!memcmp(expected[i], values, sizeof(values)));
  }
  d.options.location = -1;
  assert(b2nd_random_check(&d, 'i', sizeof(int64_t)) < 0);
  assert(b2nd_random_generate(array, &seed, &d) < 0 && seed.next_call == 2);
  assert(b2nd_to_cbuffer(array, values, sizeof(values)) == 0 && !memcmp(expected[1], values, sizeof(values)));
  const int64_t order[] = {3,1,4,2,5,0,6};
  seed.next_call = 0;
  assert(b2nd_random_permute(&seed, NULL, values, sizeof(values)-1, 0, false, array) < 0);
  assert(seed.next_call == 0);
  assert(b2nd_random_permute(&seed, array, NULL, 0, 0, false, array) == 0 && seed.next_call == 1);
  assert(b2nd_to_cbuffer(array, values, sizeof(values)) == 0);
  for (int i = 0; i < 7; i++) assert(values[i] == expected[1][order[i]]);
  seed.next_call = 0;
  assert(b2nd_random_permute(&seed, NULL, NULL, 0, 0, false, array) == 0);
  assert(b2nd_to_cbuffer(array, values, sizeof(values)) == 0 && !memcmp(order, values, sizeof(order)));
  b2nd_free(array);
  b2nd_free_ctx(ctx);
  seed.next_call = 0;
  uint8_t bytes[] = {0,1,2,3,4,5,6,7}, permuted[] = {4,2,1,5,3,7,0,6};
  shape = 8;
  assert(b2nd_random_shuffle(&seed, bytes, 7, 1, 1, &shape, 0, false) < 0);
  assert(b2nd_random_shuffle(&seed, bytes, 8, 1, 1, &shape, 0, false) == 0);
  assert(!memcmp(bytes, permuted, 8) && seed.next_call == 1);

  cp.typesize = 1;
  ctx = b2nd_create_ctx(&storage, 1, &shape, &chunks, &blocks, "|b1", 0, NULL, 0);
  assert(ctx && b2nd_empty(ctx, &array) == 0);
  uint8_t live[] = {0,1,1,0,1,1,0,1};
  b2nd_span_input rows = {.data=live, .count=8};
  assert(b2nd_sample_rows(&seed, &rows, 5, 6, array) < 0);
  assert(b2nd_sample_rows(&seed, &rows, 4, 3, array) < 0);
  assert(b2nd_sample_rows(&seed, &rows, 5, 3, array) == 0 && seed.next_call == 1);
  assert(b2nd_to_cbuffer(array, bytes, 8) == 0);
  assert(!memcmp(bytes, (uint8_t[]){0,1,0,0,0,1,0,1}, 8));
  b2nd_index_result_t ids;
  rows = (b2nd_span_input){.array=array, .count=8};
  assert(b2nd_mark_rows(array, (int64_t[]){3,8}, 2) < 0);
  assert(b2nd_mark_rows(array, (int64_t[]){6,2,2}, 3) == 0);
  assert(b2nd_mask_positions(&rows, 0, &ids) == 0 && ids.count == 5);
  assert(!memcmp(ids.positions, (int64_t[]){1,2,5,6,7}, 5 * sizeof(int64_t)));
  b2nd_index_free(&ids);
  uint8_t dense[50000];
  memset(dense, 1, sizeof(dense));
  rows = (b2nd_span_input){.data=dense, .count=sizeof(dense)};
  assert(b2nd_mask_positions(&rows, 1, &ids) == 1 && !ids.positions);
  b2nd_free(array);
  b2nd_free_ctx(ctx);
}

static void check_multidimensional_random_samples(void) {
  uint64_t states[16];
  for (size_t i = 0; i < 4; ++i) {
    states[4*i] = UINT64_C(0x0123456789abcdef) + i;
    states[4*i+1] = UINT64_C(0x0123456789abcdef);
    states[4*i+2] = UINT64_C(0xfedcba9876543211);
    states[4*i+3] = UINT64_C(0xfedcba9876543210);
  }
  for (int kind = 0; kind <= 4; ++kind) {
    int width = kind == 1 || kind == 3 ? 8 : 4;
    const char *dtype = kind == 2 ? "=i4" : width == 8 ? "=f8" : "=f4";
    blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
    cp.nthreads = 4;
    cp.typesize = width;
    blosc2_storage storage = {.cparams=&cp};
    int64_t shape[] = {3, 5};
    int32_t chunks[] = {2, 3}, blocks[] = {2, 2};
    b2nd_context_t *ctx = b2nd_create_ctx(&storage, 2, shape, chunks, blocks, dtype, 0, NULL, 0);
    b2nd_array_t *array = NULL;
    assert(ctx && b2nd_empty(ctx, &array) == 0);
    b2nd_free_ctx(ctx);
    b2nd_random_options options = {sizeof(options), (b2nd_random_kind)kind, 1, 2, UINT32_MAX-6, 106, false};
    if (kind == 0 || kind == 4) { options.location = 0; options.scale = 1; }
    assert((kind ? b2nd_random_sample(array, states, 4, &options)
                 : b2nd_random_pcg64(array, states, 4)) == 0);
    for (size_t chunk = 0; chunk < 4; ++chunk) {
      int64_t start[] = {(int64_t)(chunk/2)*2, (int64_t)(chunk%2)*3};
      int64_t extent[] = {start[0] ? 1 : 2, start[1] ? 2 : 3};
      int64_t stop[] = {start[0]+extent[0], start[1]+extent[1]}, lanes = extent[0]*extent[1];
      int32_t flat_chunk = (int32_t)lanes, flat_block = lanes < 3 ? (int32_t)lanes : 3;
      ctx = b2nd_create_ctx(&storage, 1, &lanes, &flat_chunk, &flat_block, dtype, 0, NULL, 0);
      b2nd_array_t *flat = NULL;
      assert(ctx && b2nd_empty(ctx, &flat) == 0);
      assert((kind ? b2nd_random_sample(flat, states+4*chunk, 1, &options)
                   : b2nd_random_pcg64(flat, states+4*chunk, 1)) == 0);
      uint8_t expected[48], actual[48];
      assert(b2nd_to_cbuffer(flat, expected, sizeof(expected)) == 0);
      assert(b2nd_get_slice_cbuffer(array, start, stop, actual, extent, sizeof(actual)) == 0);
      assert(memcmp(expected, actual, (size_t)lanes*width) == 0);
      b2nd_free(flat);
      b2nd_free_ctx(ctx);
    }
    b2nd_free(array);
  }
}

static void check_pcg64_nd_padding(void) {
  const int ndims[] = {2, 3, 4, B2ND_MAX_DIM, 2};
  const int64_t shapes[][4] = {{7, 11}, {5, 7, 9}, {3, 5, 7, 9}, {0}, {1, 1}};
  const int32_t chunks[][4] = {{4, 7}, {3, 4, 5}, {2, 3, 4, 5}, {0}, {5, 7}};
  const int32_t blocks[][4] = {{3, 5}, {2, 3, 3}, {2, 2, 3, 3}, {0}, {3, 4}};
  for (size_t layout = 0; layout < 5; ++layout) for (int width = 4; width <= 8; width += 4)
    for (int workers = 1; workers <= 4; workers += 3) for (int level = 0; level <= 5; level += 5) {
      int ndim = ndims[layout];
      int64_t shape[B2ND_MAX_DIM];
      int32_t chunkshape[B2ND_MAX_DIM], blockshape[B2ND_MAX_DIM];
      size_t count = 1;
      for (int d = 0; d < ndim; ++d) {
        shape[d] = layout == 3 ? 1 : shapes[layout][d];
        chunkshape[d] = layout == 3 ? 1 : chunks[layout][d];
        blockshape[d] = layout == 3 ? 1 : blocks[layout][d];
        if (layout == 3 && (d == 0 || d == ndim - 1)) {
          shape[d] = d ? 7 : 3; chunkshape[d] = d ? 5 : 2; blockshape[d] = d ? 3 : 1;
        }
        count *= 1 + (size_t)(shape[d] - 1) / chunkshape[d];
      }
      uint64_t *states = malloc(4*count*sizeof(*states));
      assert(states);
      for (size_t i = 0; i < count; ++i) {
        states[4*i] = UINT64_C(0x0123456789abcdef) + i;
        states[4*i+1] = UINT64_C(0x0123456789abcdef);
        states[4*i+2] = UINT64_C(0xfedcba9876543211);
        states[4*i+3] = UINT64_C(0xfedcba9876543210);
      }
      blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
      cp.typesize = width; cp.nthreads = workers; cp.clevel = level; cp.compcode = BLOSC_ZSTD;
      blosc2_storage storage = {.cparams = &cp};
      const char *dtype = width == 4 ? "=f4" : "=f8";
      b2nd_context_t *ctx = b2nd_create_ctx(&storage, ndim, shape, chunkshape, blockshape, dtype, 0, NULL, 0);
      b2nd_array_t *array = NULL;
      assert(ctx && b2nd_empty(ctx, &array) == 0);
      b2nd_free_ctx(ctx);
      array->extchunkshape[0]++;
      assert(b2nd_random_pcg64(array, states, count) < 0);
      array->extchunkshape[0]--;
      assert(b2nd_random_pcg64(array, states, count) == 0);
      uint8_t *raw = malloc((size_t)array->sc->chunksize);
      assert(raw);
      for (size_t chunk = 0; chunk < count; ++chunk) {
        size_t index = chunk;
        int64_t start[B2ND_MAX_DIM], stop[B2ND_MAX_DIM], extent[B2ND_MAX_DIM], lanes = 1;
        for (int d = ndim - 1; d >= 0; --d) {
          size_t grid = 1 + (size_t)(shape[d] - 1) / chunkshape[d];
          start[d] = (int64_t)(index % grid) * chunkshape[d]; index /= grid;
          extent[d] = shape[d] - start[d];
          if (extent[d] > chunkshape[d]) extent[d] = chunkshape[d];
          stop[d] = start[d] + extent[d]; lanes *= extent[d];
        }
        int32_t flat_chunk = (int32_t)lanes;
        ctx = b2nd_create_ctx(&storage, 1, &lanes, &flat_chunk, &flat_chunk, dtype, 0, NULL, 0);
        b2nd_array_t *flat = NULL;
        assert(ctx && b2nd_empty(ctx, &flat) == 0);
        assert(b2nd_random_pcg64(flat, states+4*chunk, 1) == 0);
        uint8_t *expected = malloc((size_t)lanes*width), *actual = malloc((size_t)lanes*width);
        assert(expected && actual);
        assert(b2nd_to_cbuffer(flat, expected, lanes*width) == 0);
        assert(b2nd_get_slice_cbuffer(array, start, stop, actual, extent, lanes*width) == 0);
        assert(memcmp(expected, actual, (size_t)lanes*width) == 0);
        free(expected); free(actual); b2nd_free(flat); b2nd_free_ctx(ctx);
        assert(blosc2_schunk_decompress_chunk(array->sc, (int64_t)chunk, raw, array->sc->chunksize) > 0);
        for (int64_t b = 0; b < array->extchunknitems / array->blocknitems; ++b)
          for (int64_t lane = 0; lane < array->blocknitems; ++lane) {
            int64_t block = b, item = lane;
            bool padding = false;
            for (int d = ndim - 1; d >= 0; --d) {
              int64_t grid = array->extchunkshape[d] / blockshape[d];
              int64_t pos = block % grid * blockshape[d] + item % blockshape[d];
              block /= grid; item /= blockshape[d];
              padding |= pos >= extent[d];
            }
            if (padding) for (int byte = 0; byte < width; ++byte)
              assert(raw[(b*array->blocknitems+lane)*width+byte] == 0);
          }
      }
      free(raw); free(states); b2nd_free(array);
    }
}

static void check_contract(void) {
  float x[][2] = {{1,2},{3,-1},{-2,1},{1,4}};
  int16_t y[] = {2,3,5,7};
  double z[2] = {0,0};
  b2nd_matmul_view a = {.data=x, .nbytes=sizeof(x), .typesize=8, .ndim=2, .shape={2,2}, .strides={16,8}};
  b2nd_matmul_view b = {.data=y, .nbytes=sizeof(y), .typesize=2, .ndim=2, .shape={2,2}, .strides={4,2}};
  b2nd_matmul_view out = {.data=z, .nbytes=sizeof(z), .typesize=16};
  int left[] = {1,0}, right[] = {0,1};
  b2nd_contract_spec t = {.kind={'c','i','c'}, .conjugate=true, .naxes=2, .axes={left,right}};
  b2nd_matmul_view_report report;
  assert(b2nd_contract(&a, &b, &out, &t, NULL, &report) == 0);
  assert(z[0] == 18 && z[1] == -30 && report.execution.kernel_calls == 2);
  left[1] = 1;
  assert(b2nd_contract(&a, &b, &out, &t, NULL, NULL) < 0);
  left[1] = 0;
  b.nbytes--;
  assert(b2nd_contract(&a, &b, &out, &t, NULL, NULL) < 0);
  b.nbytes++;
  b2nd_matmul_options tiny = {.max_scratch_bytes = 16};
  assert(b2nd_contract(&a, &b, &out, &t, &tiny, NULL) == 1 && z[0] == 18 && z[1] == -30);

  /* The workers share one padded output chunk. Each row has three columns. */
  enum { rows = 273 };
  int32_t tensor[4][rows], weights[4][3], result[rows][3];
  for (int k = 0; k < 4; ++k) {
    for (int i = 0; i < rows; ++i) tensor[k][i] = i + k;
    for (int j = 0; j < 3; ++j) weights[k][j] = j + 1;
  }
  blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
  cp.typesize = 4;
  blosc2_storage storage = {.cparams=&cp};
  b2nd_array_t *source, *target;
  int64_t shape[] = {2,2,rows}, dest[] = {rows,3};
  int32_t chunks[] = {2,2,80}, blocks[] = {1,1,16}, dc[] = {rows,3}, db[] = {33,2};
  b2nd_context_t *ctx = b2nd_create_ctx(&storage,3,shape,chunks,blocks,"=i4",0,NULL,0);
  assert(ctx && b2nd_from_cbuffer(ctx, &source, tensor, sizeof(tensor)) == 0);
  b2nd_free_ctx(ctx);
  ctx = b2nd_create_ctx(&storage,2,dest,dc,db,"=i4",0,NULL,0);
  assert(ctx && b2nd_zeros(ctx, &target) == 0);
  b2nd_free_ctx(ctx);
  a = (b2nd_matmul_view){.array=source, .typesize=4, .ndim=3, .shape={2,2,rows}, .strides={8*rows,4*rows,4}};
  b = (b2nd_matmul_view){.data=weights, .nbytes=sizeof(weights), .typesize=4, .ndim=3,
                         .shape={2,2,3}, .strides={24,12,4}};
  out = (b2nd_matmul_view){.array=target, .typesize=4, .ndim=2, .shape={rows,3}, .strides={12,4}};
  t = (b2nd_contract_spec){.kind={'i','i','i'}, .naxes=2, .axes={left,right}};
  b2nd_matmul_options options = {.nthreads=3};
  assert(b2nd_contract(&a, &b, &out, &t, &options, &report) == 0);
  assert(b2nd_to_cbuffer(target, result, sizeof(result)) == 0);
  for (int i = 0; i < rows; ++i)
    for (int j = 0; j < 3; ++j) assert(result[i][j] == (4*i + 6)*(j+1));
  b2nd_free(source);
  b2nd_free(target);
}

int main(void) {
  blosc2_init();
  check_contract();
  check_pcg64_nd_padding();
  check_reader_stripe();
  check_random_sample();
  check_seeded_sampling();
  check_multidimensional_random_samples();
  automatic_schedule_contract();
  expression_mask_contract();
  selected_mask_mean_contract();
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
  b2nd_array_t *ramp = NULL;
  assert(b2nd_affine(ctx, &ramp, 5.0, -0.5) == 0);
  check_indexed_order(ramp);
  b2nd_field_reader_t *reader = NULL;
  assert(b2nd_field_reader_open(ramp, 1, sizeof(double), 1024, &reader) < 0);
  assert(b2nd_field_reader_open(ramp, 0, sizeof(double), 1, &reader) < 0);
  assert(b2nd_field_reader_open(ramp, 0, sizeof(double), 1024, &reader) == 0);
  double contiguous[4];
  assert(b2nd_field_reader_read_contiguous(reader, 1, 4, contiguous, sizeof(contiguous)) == 0);
  assert(contiguous[0] == 4.5 && contiguous[1] == 4 && contiguous[2] == 3.5 && contiguous[3] == 3);
  assert(b2nd_field_reader_read_contiguous(reader, 5, 2, contiguous, sizeof(contiguous)) < 0);
  int64_t start = 5, step = -2, length = 3;
  assert(b2nd_field_reader_select(reader, &start, &step, &length) == 0);
  assert(b2nd_field_reader_read_contiguous(reader, 1, 1, contiguous, sizeof(contiguous)) < 0);
  size_t indices[] = {0, 1, 2};
  double selected[3];
  assert(b2nd_field_reader_read(reader, indices, 3, selected, sizeof(selected)) == 0);
  assert(selected[0] == 2.5 && selected[1] == 3.5 && selected[2] == 4.5);
  length = 4;
  assert(b2nd_field_reader_select(reader, &start, &step, &length) < 0);
  assert(b2nd_field_reader_read(reader, indices, 3, selected, sizeof(double)) < 0);
  b2nd_field_reader_free(reader);
  size_t offset = 0;
  b2nd_exec_dtype_t sort_type = B2ND_DTYPE_FLOAT64;
  int64_t order[6];
  assert(b2nd_argsort(ramp, &offset, &sort_type, 1, order, sizeof(order), 1) < 0);
  assert(b2nd_argsort(ramp, &offset, &sort_type, 1, order, sizeof(order), 1024) == 0);
  for (int i = 0; i < 6; i++) assert(order[i] == 5 - i);
  /* With a one-row run budget, ties must survive multiple merge passes. */
  int64_t subset[] = {2, 5, 2, 1, 0, 3};
  assert(b2nd_argsort_subset(ramp, &offset, &sort_type, 1, subset, 6, order, sizeof(order), 124) == 0);
  int64_t expected_order[] = {5, 3, 2, 2, 1, 0};
  assert(memcmp(order, expected_order, sizeof(order)) == 0);
  subset[0] = 6;
  assert(b2nd_argsort_subset(ramp, &offset, &sort_type, 1, subset, 6, order, sizeof(order), 124) < 0);
  b2nd_exec_input_spec_t filter_spec = {"v", B2ND_DTYPE_FLOAT64, 0};
  b2nd_exec_input_meta_t filter_meta = B2ND_EXEC_INPUT_META_INITIALIZER;
  filter_meta.ndim = 1;
  filter_meta.shape[0] = 6;
  filter_meta.dtype = B2ND_DTYPE_FLOAT64;
  filter_meta.itemsize = sizeof(double);
  b2nd_plan_t *filter = NULL;
  b2nd_schedule_t *selection = NULL;
  assert(b2nd_plan_from_expr("v > 3", &filter_spec, 1, NULL, NULL, &filter, NULL) == 0);
  assert(b2nd_schedule_create(filter, &filter_meta, 1, NULL, &selection, NULL) == 0);
  int64_t empty_shape[] = {0};
  b2nd_context_t *empty_ctx = b2nd_create_ctx(&storage, 1, empty_shape, chunkshape, blockshape,
                                              "<f8", DTYPE_NUMPY_FORMAT, NULL, 0);
  b2nd_array_t *compact = NULL;
  assert(empty_ctx && b2nd_empty(empty_ctx, &compact) == 0);
  assert(b2nd_select(selection, ramp, 0, sort_type, x, false, compact, NULL, 0, 1, NULL, NULL) < 0);
  assert(compact->nitems == 0);
  assert(b2nd_select(selection, ramp, 0, sort_type, x, false, compact, order, 2, 1024, NULL, NULL) == 0);
  assert(order[0] == 0 && order[1] == 1);
  double matches[4];
  assert(compact->nitems == 4 && b2nd_to_cbuffer(compact, matches, sizeof(matches)) == 0);
  assert(memcmp(matches, x_vals, sizeof(matches)) == 0);
  b2nd_free(compact);
  b2nd_free_ctx(empty_ctx);
  b2nd_schedule_free(selection);
  b2nd_plan_free(filter);
  b2nd_free(ramp);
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

  b2nd_operand_t in_op = TEST_OPERAND_INITIALIZER;
  in_op.kind = B2ND_OPERAND_VIEW;
  in_op.as.view.base = x_vals;
  in_op.as.view.capacity = sizeof(x_vals);
  in_op.as.view.strides[0] = sizeof(double);

  b2nd_output_t out_op = TEST_OUTPUT_INITIALIZER;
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
  for (int route = 0; route < 4; route++) {
    bool integer_mean = route >= 2;
    if (route % 2) {
      b2nd_exec_node_t nodes[] = {B2ND_EXEC_NODE_INITIALIZER, B2ND_EXEC_NODE_INITIALIZER};
      nodes[0].op = B2ND_OP_INPUT;
      nodes[0].dtype = B2ND_DTYPE_INT64;
      nodes[0].itemsize = 8;
      nodes[1].id = 1;
      nodes[1].op = B2ND_OP_MEAN;
      if (integer_mean) {
        nodes[1].dtype = B2ND_DTYPE_INT8;
        nodes[1].itemsize = 1;
      }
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
      if (integer_mean) reduce.accumulator = B2ND_DTYPE_INT8;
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
    assert(mean == (integer_mean ? -1.0 : (double)INT64_MAX));
    b2nd_schedule_free(sched);
    b2nd_plan_free(plan);
  }
#if B2ND_EXEC_MEAN_API >= 5
  if (b2nd_exec_mean_api() >= 5) {
    double values[] = {300.0, NAN};
    spec.dtype = meta.dtype = B2ND_DTYPE_FLOAT64;
    meta.shape[0] = 2;
    in_op.as.view.base = values;
    in_op.as.view.capacity = sizeof(values);
    for (int graph_route = 0; graph_route < 2; graph_route++) {
      if (graph_route) {
        b2nd_exec_node_t nodes[] = {B2ND_EXEC_NODE_INITIALIZER, B2ND_EXEC_NODE_INITIALIZER};
        nodes[0].op = B2ND_OP_INPUT;
        nodes[0].dtype = B2ND_DTYPE_FLOAT64;
        nodes[0].itemsize = 8;
        nodes[1].id = 1;
        nodes[1].op = B2ND_OP_MEAN;
        nodes[1].dtype = B2ND_DTYPE_INT8;
        nodes[1].itemsize = 1;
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
        reduce.accumulator = B2ND_DTYPE_INT8;
        b2nd_expr_options_t expr = B2ND_EXPR_OPTIONS_INITIALIZER;
        expr.reduce = &reduce;
        assert(b2nd_plan_from_expr("v", &spec, 1, NULL, &expr, &plan, &err) == B2ND_EXEC_SUCCESS);
      }
      b2nd_schedule_options_t options = B2ND_SCHEDULE_OPTIONS_INITIALIZER;
      options.tile_items = 1;
      assert(b2nd_schedule_create(plan, &meta, 1, &options, &sched, &err) == B2ND_EXEC_SUCCESS);
      double mean;
      out_op.as.view.base = &mean;
      out_op.as.view.capacity = sizeof(mean);
      for (int workers = 1; workers <= 4; workers *= 4) {
        b2nd_run_options_t run = B2ND_RUN_OPTIONS_INITIALIZER;
        run.workers = workers;
        b2nd_exec_report_t report = B2ND_EXEC_REPORT_INITIALIZER;
        assert(b2nd_execute(sched, &in_op, 1, &out_op, &run, &report, &err) == B2ND_EXEC_SUCCESS);
        assert(mean == 63.5 && report.fp.flags == B2ND_FP_INVALID);
        assert(report.cast_flags == B2ND_FP_INVALID && !report.mean_divide_flags && !report.scan_arithmetic_flags);
      }
      b2nd_schedule_free(sched);
      b2nd_plan_free(plan);
    }
  }
#endif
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
  check_scans();
  check_empty_and_single_scan_group();
  check_flattened_scans();
  check_streamed_reduction_outputs();
  check_streamed_multidimensional_reduction();
  check_streamed_decode_failure();
  check_inplace_scans();
  check_scan_first_value_bits();
#ifdef B2ND_GROUP_COUNTS_API
  check_group_counts();
  check_group_columns();
  check_parallel_group_sum_mean();
#endif
#ifdef B2ND_ARGSORT_ROWS_API
  check_argsort_rows();
  check_argsort_parallel_rows();
  check_argsort_views();
  check_index_runs();
  check_index_lookup();
  check_extended();
  check_utf8_compare();
  check_summaries();
#endif
#ifdef B2ND_MATMUL_INTEGER_API
  check_integer_matmul();
#endif
#if B2ND_EXEC_COMPLEX_REDUCTIONS_API >= 8
  check_bound_views();
  check_row_projection();
  check_time_counts();
  check_text_views();
  check_complex_reductions();
  check_accumulator_conversions();
  check_map_boundaries();
  check_complex_exp();
#endif
  blosc2_destroy();
  return 0;
}
