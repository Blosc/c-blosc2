/* Opt-in native experiment, not a production executor or installed API. */
#include "b2nd-exec-private.h"
#include "b2nd-exec-storage.h"
#include "miniexpr_reduce.h"
#include <assert.h>
#include <fenv.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct {
    blosc2_context *decoder;
    double *input;
    me_status status;
    size_t decodes, evaluations, jit_calls, interpreter_calls, failures;
    unsigned flags;
    bool supported;
} worker;

typedef struct {
    const b2nd_array_t *array;
    const me_kernel *kernel;
    bool identity;
    worker *workers;
    size_t nworkers, chunk, fail_block;
    const uint8_t *encoded;
    int32_t cbytes;
    uint64_t *partials;
    uint8_t *seen;
} context;

typedef struct {
    size_t block_decodes, chunk_fetches, evaluations, map_calls, jit_calls, interpreter_calls;
    size_t owned_scratch, failures, tasks, decode_bytes, metadata_bytes, driver_bytes;
    unsigned flags;
    bool supported;
} prefilter_min_report;

static int prefilter(blosc2_prefilter_params *p) {
    context *ctx = p->user_data;
    if (p->tid < 0 || (size_t)p->tid >= ctx->nworkers || p->nblock < 0) return -1;
    worker *w = &ctx->workers[p->tid];
    if (w->status != ME_SUCCESS) return -1;
    size_t block_items = (size_t)ctx->array->blocknitems;
    size_t local = (size_t)p->nblock * block_items;
    size_t chunk_items = (size_t)ctx->array->chunkshape[0];
    size_t origin = ctx->chunk * chunk_items + local;
    if (local >= chunk_items || origin >= (size_t)ctx->array->nitems) return 1;
    size_t count = (size_t)ctx->array->nitems - origin;
    if (count > chunk_items - local) count = chunk_items - local;
    if (count > block_items) count = block_items;
    size_t logical_block = ctx->chunk * ((size_t)ctx->array->extchunknitems / block_items) +
                           (size_t)p->nblock;
    if (logical_block == ctx->fail_block) {
        w->failures++;
        w->status = ME_ERR_EVAL;
        return -1;
    }
    int got = blosc2_getitem_ctx(w->decoder, ctx->encoded, ctx->cbytes,
                                (int)local, (int)block_items, w->input,
                                (int32_t)(block_items * sizeof(double)));
    if (got != (int)(block_items * sizeof(double))) {
        w->status = ME_ERR_EVAL;
        return -1;
    }
    w->decodes++;
    /* Decoder flags must not enter the numerical map/reducer report. */
    me_fp_scope scope;
    me_fp_status fp = {0}, map_fp = {0};
    me_error error = {0};
    w->status = me_fp_scope_begin(&scope, &fp, &error);
    if (w->status != ME_SUCCESS) return -1;
    const void *values = w->input;
    if (!ctx->identity) {
        me_buffer input = {w->input, count * sizeof(double)};
        me_block block = ME_BLOCK_INITIALIZER;
        block.nitems = count;
        me_run_options options = ME_RUN_OPTIONS_INITIALIZER;
        options.fp_status = &map_fp;
        me_execution_backend backend = ME_BACKEND_NONE;
        w->status = me_eval_block_backend(ctx->kernel, &input, 1,
            (me_mut_buffer){p->output, count * sizeof(double)}, &block,
            &options, &backend, &error);
        w->jit_calls += backend == ME_BACKEND_JIT;
        w->interpreter_calls += backend == ME_BACKEND_INTERPRETER;
        values = p->output;
    }
    if (w->status == ME_SUCCESS &&
        !me_extrema_span(ME_FLOAT64, values, count, 0, false, true, &ctx->partials[p->nblock])) {
        w->status = ME_ERR_EVAL;
    }
    me_status end_status = me_fp_scope_end(&scope, &error);
    if (w->status == ME_SUCCESS) w->status = end_status;
    w->flags |= fp.flags | map_fp.flags;
    w->supported &= fp.supported && (ctx->identity || map_fp.supported);
    if (w->status != ME_SUCCESS) return -1;
    ctx->seen[p->nblock] = 1;
    w->evaluations++;
    /* Disposable output: no filtering, compression or output publication. */
    return 1;
}

static me_status run_prefilter(const b2nd_exec_schedule *schedule, const b2nd_array_t *array,
                              size_t nworkers, unsigned raise_mask, size_t fail_block,
                              double *output, prefilter_min_report *r) {
    *r = (prefilter_min_report){.supported = true};
    b2nd_exec_plan_info info = {0};
    b2nd_exec_schedule_info si = {0};
    const me_kernel *kernel = b2nd_exec_schedule_kernel(schedule, &info, &si, NULL);
    const uint16_t endian_probe = 1;
    const char *native_dtype = *(const uint8_t *)&endian_probe ? "<f8" : ">f8";
    if (!array || !array->sc || array->ndim != 1 || array->nitems <= 0 || array->sc->frame ||
        array->sc->typesize != sizeof(double) ||
        (strcmp(array->dtype, "=f8") && strcmp(array->dtype, native_dtype)) ||
        array->blocknitems <= 0 || array->chunkshape[0] <= 0 ||
        array->extchunknitems > INT32_MAX / (int64_t)sizeof(double) ||
        si.nitems != (size_t)array->nitems ||
        info.ninputs != 1 || info.reducer != ME_REDUCTION_MIN ||
        info.map_dtype != ME_FLOAT64 || info.dtype != ME_FLOAT64 ||
        info.has_where || info.has_initial || info.has_axes || !info.partitionable ||
        !nworkers || nworkers > B2ND_EXEC_MAX_TASKS ||
        (raise_mask & ~(ME_FP_INVALID | ME_FP_DIVIDE | ME_FP_OVERFLOW | ME_FP_UNDERFLOW))) {
        return ME_ERR_UNSUPPORTED;
    }
    size_t block_bytes = (size_t)array->blocknitems * sizeof(double);
    size_t chunk_bytes = (size_t)array->extchunknitems * sizeof(double);
    size_t nblocks = chunk_bytes / block_bytes;
    size_t capacity = BLOSC2_MAX_OVERHEAD + (nblocks * 36 > 128 ? nblocks * 36 : 128);
    context ctx = {.array = array, .kernel = kernel, .identity = info.identity,
                   .nworkers = nworkers, .fail_block = fail_block};
    ctx.workers = calloc(nworkers, sizeof(worker));
    ctx.partials = calloc(nblocks, sizeof(uint64_t));
    ctx.seen = calloc(nblocks, 1);
    void *driver = malloc(chunk_bytes);
    void *placeholder = malloc(capacity);
    if (!ctx.workers || !ctx.partials || !ctx.seen || !driver || !placeholder) abort();
    r->owned_scratch = nworkers * (sizeof(worker) + block_bytes) +
                       nblocks * (sizeof(uint64_t) + 1) + chunk_bytes + capacity;
    r->decode_bytes = nworkers * block_bytes;
    r->metadata_bytes = nworkers * sizeof(worker) + nblocks * (sizeof(uint64_t) + 1);
    r->driver_bytes = chunk_bytes + capacity;
    for (size_t w = 0; w < nworkers; w++) {
        blosc2_dparams dp = BLOSC2_DPARAMS_DEFAULTS;
        dp.nthreads = 1;
        ctx.workers[w].decoder = blosc2_create_dctx(dp);
        ctx.workers[w].input = malloc(block_bytes);
        ctx.workers[w].supported = true;
        if (!ctx.workers[w].decoder || !ctx.workers[w].input) abort();
    }
    blosc2_prefilter_params params = {.user_data = &ctx, .output_is_disposable = true};
    blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
    cp.typesize = sizeof(double);
    cp.blocksize = (int32_t)block_bytes;
    cp.nthreads = (int16_t)nworkers;
    cp.prefilter = prefilter;
    cp.preparams = &params;
    blosc2_context *compressor = blosc2_create_cctx(cp);
    if (!compressor || blosc2_set_prefilter_full_write(compressor, true) < 0) abort();
    uint64_t acc = 0;
    bool initialized = false;
    me_status status = ME_SUCCESS;
    me_error error = {0};
    me_fp_status fp = {0};
    me_fp_scope scope;
    status = me_fp_scope_begin(&scope, &fp, &error);
    if (status != ME_SUCCESS) abort();
    if (raise_mask && !fp.supported) status = ME_ERR_UNSUPPORTED;
    for (ctx.chunk = 0; status == ME_SUCCESS && ctx.chunk < (size_t)array->sc->nchunks; ctx.chunk++) {
        uint8_t *encoded = NULL;
        bool needs_free = false;
        int cbytes = blosc2_schunk_get_chunk(array->sc, (int64_t)ctx.chunk, &encoded, &needs_free);
        r->chunk_fetches++;
        int32_t nbytes = 0, actual_cbytes = 0, actual_block = 0;
        if (cbytes < 0 || !encoded ||
            blosc2_cbuffer_sizes(encoded, &nbytes, &actual_cbytes, &actual_block) < 0 ||
            nbytes != (int32_t)chunk_bytes || actual_cbytes > cbytes ||
            actual_block != (int32_t)block_bytes) {
            status = ME_ERR_EVAL;
        } else {
            ctx.encoded = encoded;
            ctx.cbytes = cbytes;
            memset(ctx.seen, 0, nblocks);
            int rc = blosc2_compress_ctx(compressor, driver, (int32_t)chunk_bytes,
                                         placeholder, (int32_t)capacity);
            for (size_t w = 0; w < nworkers; w++) {
                if (ctx.workers[w].status != ME_SUCCESS) status = ctx.workers[w].status;
            }
            if (rc <= 0 && status == ME_SUCCESS) status = ME_ERR_EVAL;
            me_fp_scope merge_scope;
            me_fp_status merge_fp = {0};
            me_status merge_status = me_fp_scope_begin(&merge_scope, &merge_fp, &error);
            if (merge_status != ME_SUCCESS) status = merge_status;
            for (size_t b = 0; status == ME_SUCCESS && b < nblocks; b++) {
                size_t local = b * (size_t)array->blocknitems;
                size_t origin = ctx.chunk * (size_t)array->chunkshape[0] + local;
                if (local >= (size_t)array->chunkshape[0] || origin >= (size_t)array->nitems) break;
                if (!ctx.seen[b] ||
                    !me_extrema_span(ME_FLOAT64, &ctx.partials[b], 1, acc, initialized, true, &acc)) {
                    status = ME_ERR_EVAL;
                }
                initialized = true;
            }
            if (merge_status == ME_SUCCESS) {
                merge_status = me_fp_scope_end(&merge_scope, &error);
                if (status == ME_SUCCESS) status = merge_status;
                r->flags |= merge_fp.flags;
                r->supported &= merge_fp.supported;
            }
        }
        if (needs_free) free(encoded);
    }
    me_status end_status = me_fp_scope_end(&scope, &error);
    if (status == ME_SUCCESS) status = end_status;
    /* The outer scope restores the caller but includes compression machinery.
     * Only map/reducer and ordered-merge scopes contribute numerical flags. */
    r->supported &= fp.supported;
    for (size_t w = 0; w < nworkers; w++) {
        worker *p = &ctx.workers[w];
        r->block_decodes += p->decodes;
        r->evaluations += p->evaluations;
        r->map_calls += ctx.identity ? 0 : p->evaluations;
        r->jit_calls += p->jit_calls;
        r->interpreter_calls += p->interpreter_calls;
        r->failures += p->failures;
        r->tasks += p->evaluations != 0;
        r->flags |= p->flags;
        r->supported &= p->supported;
        free(p->input);
        blosc2_free_ctx(p->decoder);
    }
    blosc2_free_ctx(compressor);
    free(ctx.workers);
    free(ctx.partials);
    free(ctx.seen);
    free(driver);
    free(placeholder);
    if (status == ME_SUCCESS && (r->flags & raise_mask)) status = ME_ERR_EVAL;
    if (status == ME_SUCCESS) memcpy(output, &acc, sizeof(acc));
    return status;
}

#ifndef B2ND_PREFILTER_MIN_EMBEDDED
static bool integer_capture;
static bool python_compression, python_defaults;

static b2nd_exec_plan *prepare(bool jit, bool identity) {
    b2nd_exec_node nodes[4] = {0};
    for (size_t i = 0; i < 4; i++) {
        nodes[i].struct_size = sizeof(nodes[i]);
        nodes[i].id = (uint32_t)i;
    }
    nodes[0].op = B2ND_EXEC_INPUT;
    nodes[0].dtype = ME_FLOAT64;
    nodes[0].itemsize = sizeof(double);
    nodes[1].op = B2ND_EXEC_CAPTURE;
    nodes[1].category = ME_CAPTURE_WEAK;
    nodes[1].dtype = integer_capture ? ME_INT64 : ME_FLOAT64;
    nodes[1].itemsize = sizeof(double);
    nodes[1].scalar_size = sizeof(double);
    double one = 1;
    int64_t int_one = 1;
    memcpy(nodes[1].scalar, integer_capture ? (const void *)&int_one : (const void *)&one, sizeof(one));
    nodes[2].op = B2ND_EXEC_ADD;
    nodes[2].nargs = 2;
    nodes[2].args[0] = 0; nodes[2].args[1] = 1;
    nodes[3].op = B2ND_EXEC_MIN;
    nodes[3].nargs = 1;
    nodes[3].args[0] = identity ? 0 : 2;
    b2nd_exec_descriptor d = {sizeof(d), nodes, 4, 1, 3};
    b2nd_exec_options options = B2ND_EXEC_OPTIONS_INITIALIZER;
    options.execution = jit ? ME_EXEC_REQUIRE_JIT : ME_EXEC_INTERPRET;
    if (python_defaults) options.math_backend = ME_MATH_ACCELERATE;
    b2nd_exec_plan *plan = NULL;
    me_error error = {0};
    me_status status = b2nd_exec_prepare(&d, &options, &plan, &error);
    if (status != ME_SUCCESS) fprintf(stderr, "prepare: %s\n", error.message);
    assert(status == ME_SUCCESS);
    return plan;
}

static b2nd_array_t *make_array(const double *values, size_t count, int32_t chunk, int32_t block) {
    int64_t shape[] = {(int64_t)count};
    blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
    cp.typesize = sizeof(double);
    cp.nthreads = 4;
    if (python_compression) {
        cp.compcode = BLOSC_ZSTD;
        cp.clevel = 1;
        cp.splitmode = BLOSC_AUTO_SPLIT;
    }
    blosc2_storage storage = {.cparams = &cp};
    b2nd_context_t *ctx = b2nd_create_ctx(&storage, 1, shape, &chunk, &block, "=f8", 0, NULL, 0);
    b2nd_array_t *array = NULL;
    assert(ctx && b2nd_from_cbuffer(ctx, &array, values, count * sizeof(double)) == 0);
    b2nd_free_ctx(ctx);
    return array;
}

static b2nd_exec_schedule *specialize(b2nd_exec_plan *plan, size_t items, size_t tile) {
    b2nd_exec_input_meta meta = {ME_FLOAT64, sizeof(double), 1, {(int64_t)items}};
    b2nd_exec_schedule *schedule = NULL;
    me_error error = {0};
    assert(b2nd_exec_specialize(plan, &meta, 1, tile, tile * sizeof(double),
                               &schedule, &error) == ME_SUCCESS);
    return schedule;
}

static me_status run_reader(const b2nd_exec_schedule *schedule, const b2nd_array_t *array,
                            size_t workers, double *out, b2nd_exec_storage_report *r) {
    const b2nd_array_t *inputs[] = {array};
    b2nd_exec_jobs jobs = {sizeof(jobs), workers, 1 << 20};
    me_error error = {0};
    return b2nd_exec_execute_arrays_ex(schedule, inputs, NULL, 1,
        (me_mut_buffer){out, sizeof(*out)}, 0, 64 << 20, 1 << 20, &jobs, r, &error);
}

static double now(void) {
    struct timespec t;
    assert(clock_gettime(CLOCK_MONOTONIC, &t) == 0);
    return (double)t.tv_sec * 1000 + (double)t.tv_nsec / 1e6;
}

static void poison_padding(b2nd_array_t *array) {
    size_t bytes = (size_t)array->extchunknitems * sizeof(double);
    uint64_t *physical = malloc(bytes);
    assert(physical);
    for (int64_t c = 0; c < array->sc->nchunks; c++) {
        assert(blosc2_schunk_decompress_chunk(array->sc, c, physical, (int32_t)bytes) == (int)bytes);
        for (size_t i = 0; i < (size_t)array->extchunknitems; i++) {
            if (i >= (size_t)array->chunkshape[0] ||
                (size_t)c * (size_t)array->chunkshape[0] + i >= (size_t)array->nitems) {
                physical[i] = UINT64_C(0x7ff0000000000001);
            }
        }
        assert(blosc2_schunk_update_buffer(array->sc, c, physical, (int32_t)bytes) >= 0);
    }
    free(physical);
}

static void contracts(bool jit) {
    for (int identity = 0; identity < 2; identity++) {
        b2nd_exec_plan *plan = prepare(jit, identity != 0);
        b2nd_exec_schedule *schedule = specialize(plan, 1027, 13);
        for (int test = 0; test < 3; test++) {
            double values[1027] = {0};
            if (test == 0) {
                values[1] = -0.0;
            } else {
                /* Distinct payloads straddle blocks/chunks; first logical NaN
                 * wins. Also check sNaN flag union and quieting. */
                uint64_t first = test == 1 ? UINT64_C(0x7ff8000000001234) :
                                            UINT64_C(0x7ff0000000001234);
                uint64_t second = UINT64_C(0x7ff8000000005678);
                memcpy(&values[17], &first, sizeof(first));
                memcpy(&values[500], &second, sizeof(second));
            }
            b2nd_array_t *array = make_array(values, 1027, 47, 13);
            poison_padding(array);
            int64_t current = array->sc->current_nchunk;
            for (size_t workers = 1; workers <= 4; workers += 3) {
                double a = -77, b = -77;
                b2nd_exec_storage_report r;
                prefilter_min_report p;
                assert(run_reader(schedule, array, workers, &a, &r) == ME_SUCCESS);
                fenv_t caller;
                assert(fegetenv(&caller) == 0);
                assert(feraiseexcept(FE_DIVBYZERO) == 0);
                int flags_before = fetestexcept(FE_ALL_EXCEPT);
                assert(run_prefilter(schedule, array, workers, 0, SIZE_MAX, &b, &p) == ME_SUCCESS);
                assert(fetestexcept(FE_ALL_EXCEPT) == flags_before);
                assert(fesetenv(&caller) == 0);
                assert(!memcmp(&a, &b, sizeof(a)));
                assert(p.flags == r.execution.fp.flags);
                assert(p.supported == r.execution.fp.supported);
                assert(array->sc->current_nchunk == current);
                if (p.flags & ME_FP_INVALID) {
                    b = -77;
                    assert(run_prefilter(schedule, array, workers, ME_FP_INVALID,
                                         SIZE_MAX, &b, &p) == ME_ERR_EVAL);
                    assert(b == -77);
                }
            }
            b2nd_free(array);
        }
        b2nd_exec_schedule_free(schedule);
        b2nd_exec_plan_free(plan);
    }
}

static int compare_times(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

static void cold_benchmark(const b2nd_exec_schedule *schedule, const b2nd_array_t *array,
                           bool use_prefilter, bool jit, double setup_ms) {
    prefilter_min_report p = {0};
    b2nd_exec_storage_report r = {0};
    double result = -77, cold_ms = 0, times[11];
    /* First call, then two more warmups, then eleven warmed measurements.
     * Preparation/specialization were timed by the caller, before this call. */
    for (size_t i = 0; i < 14; i++) {
        double start = now();
        me_status status = use_prefilter ?
            run_prefilter(schedule, array, 4, 0, SIZE_MAX, &result, &p) :
            run_reader(schedule, array, 4, &result, &r);
        double elapsed = now() - start;
        assert(status == ME_SUCCESS && result == 1);
        if (i == 0) {
            cold_ms = elapsed;
            size_t calls = jit ? (use_prefilter ? p.jit_calls : r.execution.jit_calls) :
                                (use_prefilter ? p.interpreter_calls : r.execution.interpreter_calls);
            assert(calls == 3907);
        }
        if (i >= 3) times[i - 3] = elapsed;
    }
    qsort(times, 11, sizeof(*times), compare_times);
    double logical_bytes = (double)array->nitems * sizeof(double);
    printf("{\"language\":\"C\",\"transport\":\"%s\",\"jit\":%s,"
           "\"codec\":\"BLOSCLZ\",\"clevel\":5,\"splitmode\":\"FORWARD_COMPAT_SPLIT\","
           "\"capture\":\"int64\",\"math_backend\":\"accelerate\",\"fp_mode\":\"strict\","
           "\"input_compressed_bytes\":%lld,\"logical_input_bytes\":%.0f,"
           "\"setup_ms\":%.6f,\"cold_compute_ms\":%.6f,\"cold_total_ms\":%.6f,"
           "\"median_ms\":%.6f,\"cold_gbps\":%.6f,\"warm_gbps\":%.6f}\n",
           use_prefilter ? "prefilter" : "reader", jit ? "true" : "false",
           (long long)array->sc->cbytes, logical_bytes, setup_ms, cold_ms, setup_ms + cold_ms,
           times[5], logical_bytes / (setup_ms + cold_ms) / 1e6, logical_bytes / times[5] / 1e6);
}

int main(int argc, char **argv) {
    blosc2_init();
    bool cold = argc == 4 && strcmp(argv[1], "--cold-blosclz") == 0;
    if (cold) {
        assert(!strcmp(argv[2], "reader") || !strcmp(argv[2], "prefilter"));
        assert(!strcmp(argv[3], "on") || !strcmp(argv[3], "off"));
    }
    bool matched_blosclz = cold ||
                          (argc == 2 && strcmp(argv[1], "--benchmark-blosclz-python-policy") == 0);
    python_defaults = matched_blosclz || (argc == 2 && strcmp(argv[1], "--benchmark-python-defaults") == 0);
    integer_capture = python_defaults || (argc == 2 && strcmp(argv[1], "--benchmark-int-capture") == 0);
    python_compression = (python_defaults && !matched_blosclz) ||
                         (argc == 2 && strcmp(argv[1], "--benchmark-zstd") == 0);
    bool benchmark = integer_capture || python_compression ||
                     (argc == 2 && strcmp(argv[1], "--benchmark") == 0);
    assert(argc == 1 || benchmark);
    size_t items = benchmark ? 16000019 : 1027;
    double *values = malloc(items * sizeof(double));
    assert(values);
    for (size_t i = 0; i < items; i++) values[i] = (double)i;
    b2nd_array_t *array = make_array(values, items, benchmark ? 262144 : 47, benchmark ? 4096 : 13);
    for (int jit = 0; jit < 2; jit++) {
        if (cold && (jit != 0) != (strcmp(argv[3], "on") == 0)) continue;
        double setup_start = cold ? now() : 0;
        b2nd_exec_plan *plan = prepare(jit != 0, false);
        b2nd_exec_plan_info plan_info = {0};
        assert(b2nd_exec_describe(plan, &plan_info) == ME_SUCCESS);
        b2nd_exec_schedule *schedule = specialize(plan, items, benchmark ? 4096 : 13);
        if (cold) {
            cold_benchmark(schedule, array, !strcmp(argv[2], "prefilter"), jit != 0, now() - setup_start);
            b2nd_exec_schedule_free(schedule);
            b2nd_exec_plan_free(plan);
            continue;
        }
        double a = -77, b = -77;
        prefilter_min_report p;
        b2nd_exec_storage_report r;
        assert(run_reader(schedule, array, 4, &a, &r) == ME_SUCCESS);
        assert(run_prefilter(schedule, array, 4, 0, SIZE_MAX, &b, &p) == ME_SUCCESS);
        if (a != 1 || b != 1 || r.execution.fp.flags != p.flags) {
            fprintf(stderr, "jit=%d reader=%.17g prefilter=%.17g flags=%u/%u evals=%zu\n",
                    jit, a, b, r.execution.fp.flags, p.flags, p.evaluations);
        }
        assert(a == 1 && b == 1 && r.execution.fp.flags == p.flags);
        assert(jit ? (p.jit_calls == p.evaluations && !p.interpreter_calls) :
                     (p.interpreter_calls == p.evaluations && !p.jit_calls));
        if (benchmark) {
            for (size_t round = 0; round < 4; round++) {
                for (size_t sample = 0; sample < 7; sample++) {
                    double times[2];
                    for (size_t step = 0; step < 2; step++) {
                        size_t route = (round + step) % 2;
                        double start = now();
                        if (route == 0) assert(run_reader(schedule, array, 4, &a, &r) == ME_SUCCESS);
                        else assert(run_prefilter(schedule, array, 4, 0, SIZE_MAX, &b, &p) == ME_SUCCESS);
                        times[route] = now() - start;
                    }
                    assert(a == 1 && b == 1);
                    printf("{\"jit\":%s,\"round\":%zu,\"reader_ms\":%.6f,\"prefilter_ms\":%.6f}\n",
                           jit ? "true" : "false", round, times[0], times[1]);
                }
            }
            printf("{\"jit\":%s,\"capture\":\"%s\",\"compression\":\"%s\","
                   "\"fp_mode\":\"%s\",\"math_backend\":\"%s\",\"input_compressed_bytes\":%lld,"
                   "\"reader_decode_bytes\":%zu,\"reader_worker_bytes\":%zu,"
                   "\"reader_chunk_decodes\":%zu,\"prefilter_owned_bytes\":%zu,"
                   "\"prefilter_block_decodes\":%zu,\"prefilter_chunk_fetches\":%zu,"
                   "\"evaluations\":%zu}\n", jit ? "true" : "false",
                   integer_capture ? "int64" : "float64",
                   python_compression ? "zstd-1-auto" : "blosclz-5-forward",
                   plan_info.fp_mode, plan_info.math_backend, (long long)array->sc->cbytes, r.decode_bytes,
                   r.execution.worker_bytes, r.decodes, p.owned_scratch, p.block_decodes,
                   p.chunk_fetches, p.evaluations);
        } else {
            b = -77;
            assert(run_prefilter(schedule, array, 4, 0, 2, &b, &p) == ME_ERR_EVAL);
            assert(b == -77 && p.failures == 1);
        }
        b2nd_exec_schedule_free(schedule);
        b2nd_exec_plan_free(plan);
        if (!benchmark) contracts(jit != 0);
    }
    b2nd_free(array);
    free(values);
    blosc2_destroy();
    return 0;
}
#endif
