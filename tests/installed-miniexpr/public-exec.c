#undef NDEBUG
#include <b2nd_exec.h>

#include <assert.h>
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
    assert(report.read_calls > 0);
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
}

#if B2ND_EXEC_COMPLEX_REDUCTIONS_API >= 8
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
  for (int scan = 0; scan < 2; scan++) {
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
    nodes[2].op = scan ? B2ND_OP_CUMULATIVE_SUM : B2ND_OP_MEAN;
    nodes[2].nargs = 1;
    nodes[2].args[0] = 1;
    nodes[2].has_axes = true;
    nodes[2].naxes = 1;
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
      output.as.view.strides[0] = scan ? 48 : 16;
      output.as.view.strides[1] = 16;
      b2nd_exec_report_t report = B2ND_EXEC_REPORT_INITIALIZER;
      b2nd_exec_status_t status = b2nd_execute(schedule, &input, 1, &output, NULL, &report, &error);
      if (status != B2ND_EXEC_SUCCESS) fprintf(stderr, "complex exp scan=%d stored=%d: %s\n", scan, stored, error.message);
      assert(status == B2ND_EXEC_SUCCESS);
      assert(actual[0][0] == 1 && actual[0][1] == 0);
      assert(report.complex_map_ops == 8 && report.complex_map_flags == B2ND_FP_OVERFLOW);
      if (scan) {
        assert(actual[1][0] == 2 && actual[2][0] == 3 && actual[4][0] == 2);
        assert(actual[5][0] == INFINITY && actual[5][1] == 0);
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
  b2nd_free(live);
  b2nd_free(values);
  b2nd_free(keys);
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
    values[i] = i % 17 ? (double)((int)(i % 7) - 3) : NAN;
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

int main(void) {
  blosc2_init();
  check_pcg64_nd_padding();
  check_reader_stripe();
  check_random_sample();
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
  check_parallel_group_sum_mean();
#endif
#ifdef B2ND_ARGSORT_ROWS_API
  check_argsort_rows();
#endif
#ifdef B2ND_MATMUL_INTEGER_API
  check_integer_matmul();
#endif
#if B2ND_EXEC_COMPLEX_REDUCTIONS_API >= 8
  check_complex_exp();
#endif
  blosc2_destroy();
  return 0;
}
