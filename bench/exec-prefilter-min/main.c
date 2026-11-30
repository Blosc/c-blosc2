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
    blosc2_context *decoder2;
    double *input2, *block2;
    size_t chunk2, index2, secondary_decodes, cache_hits, gathered_bytes;
    me_status status;
    size_t decodes, evaluations, jit_calls, interpreter_calls, failures;
    unsigned flags;
    bool supported;
} worker;

typedef struct {
    const b2nd_array_t *array;
    const b2nd_array_t *array2;
    uint8_t **encoded2;
    int32_t *cbytes2;
    bool *free2;
    bool cache2, split2;
    const me_kernel *kernel;
    bool identity;
    double *destination;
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
    size_t decoded_bytes, cache_hits, gather_bytes, gathered_bytes;
    unsigned flags;
    bool supported;
} prefilter_min_report;

/* Return only the logical portion of one secondary block. The same cache
 * supplies both gather and split-call controls; padding never participates. */
static const double *secondary_piece(context *ctx, worker *w, size_t origin, size_t *count) {
    const b2nd_array_t *array = ctx->array2;
    size_t chunk_items = (size_t)array->chunkshape[0];
    size_t block_items = (size_t)array->blocknitems;
    size_t chunk = origin / chunk_items;
    size_t local = origin % chunk_items;
    size_t index = local / block_items;
    size_t offset = local % block_items;
    if (*count > block_items - offset) *count = block_items - offset;
    if (*count > chunk_items - local) *count = chunk_items - local;
    if (ctx->cache2 && w->chunk2 == chunk && w->index2 == index) {
        w->cache_hits++;
    } else {
        int bytes = (int)(block_items * sizeof(double));
        int got = blosc2_getitem_ctx(w->decoder2, ctx->encoded2[chunk], ctx->cbytes2[chunk],
                                    (int)(index * block_items), (int)block_items, w->block2, bytes);
        if (got != bytes) {
            w->status = ME_ERR_EVAL;
            return NULL;
        }
        w->secondary_decodes++;
        w->chunk2 = chunk;
        w->index2 = index;
    }
    return w->block2 + offset;
}

static const double *secondary_span(context *ctx, worker *w, size_t origin, size_t count) {
    size_t done = 0;
    while (done < count) {
        size_t take = count - done;
        const double *piece = secondary_piece(ctx, w, origin + done, &take);
        if (!piece) return NULL;
        if (take == count) return piece;
        memcpy(w->input2 + done, piece, take * sizeof(double));
        w->gathered_bytes += take * sizeof(double);
        done += take;
    }
    return w->input2;
}

static void eval_piece(context *ctx, worker *w, const double *first,
                       const double *second, void *destination, size_t count) {
    me_buffer inputs[] = {{first, count * sizeof(double)}, {second, count * sizeof(double)}};
    me_block block = ME_BLOCK_INITIALIZER;
    block.nitems = count;
    me_run_options options = ME_RUN_OPTIONS_INITIALIZER;
    me_fp_status fp = {0};
    options.fp_status = &fp;
    me_error error = {0};
    me_execution_backend backend = ME_BACKEND_NONE;
    w->status = me_eval_block_backend(ctx->kernel, inputs, ctx->array2 ? 2 : 1,
        (me_mut_buffer){destination, count * sizeof(double)}, &block,
        &options, &backend, &error);
    w->jit_calls += backend == ME_BACKEND_JIT;
    w->interpreter_calls += backend == ME_BACKEND_INTERPRETER;
    w->flags |= fp.flags;
    w->supported &= fp.supported;
}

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
    if (ctx->array2) {
        if (ctx->split2) {
            size_t done = 0;
            while (done < count) {
                size_t take = count - done;
                const double *second = secondary_piece(ctx, w, origin + done, &take);
                if (!second) return -1;
                eval_piece(ctx, w, w->input + done, second, ctx->destination + origin + done, take);
                if (w->status != ME_SUCCESS) return -1;
                done += take;
            }
        } else {
            const double *second = secondary_span(ctx, w, origin, count);
            if (!second) return -1;
            eval_piece(ctx, w, w->input, second, ctx->destination + origin, count);
            if (w->status != ME_SUCCESS) return -1;
        }
        /* Both map variants collect numerical FP status only inside each
         * kernel call, after decoding. Neither needs the reducer's outer
         * scope, which would include decoder flags in the split case. */
        ctx->seen[p->nblock] = 1;
        w->evaluations++;
        return 1;
    }
    /* Decoder flags must not enter the numerical map/reducer report. */
    me_fp_scope scope;
    me_fp_status fp = {0};
    me_error error = {0};
    w->status = me_fp_scope_begin(&scope, &fp, &error);
    if (w->status != ME_SUCCESS) return -1;
    const void *values = w->input;
    if (!ctx->identity) {
        void *destination = ctx->destination ? (void *)(ctx->destination + origin) : (void *)p->output;
        eval_piece(ctx, w, w->input, NULL, destination, count);
        values = destination;
    }
    if (ctx->destination && ctx->identity) {
        memcpy(ctx->destination + origin, values, count * sizeof(double));
    }
    if (!ctx->destination && w->status == ME_SUCCESS &&
        !me_extrema_span(ME_FLOAT64, values, count, 0, false, true, &ctx->partials[p->nblock])) {
        w->status = ME_ERR_EVAL;
    }
    me_status end_status = me_fp_scope_end(&scope, &error);
    if (w->status == ME_SUCCESS) w->status = end_status;
    w->flags |= fp.flags;
    w->supported &= fp.supported;
    if (w->status != ME_SUCCESS) return -1;
    ctx->seen[p->nblock] = 1;
    w->evaluations++;
    /* Disposable output: no filtering, compression or output publication. */
    return 1;
}

static me_status run_prefilter_pair(const b2nd_exec_schedule *schedule, const b2nd_array_t *array,
                              const b2nd_array_t *array2,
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
        info.ninputs != (array2 ? 2u : 1u) ||
        (info.reduction ? info.reducer != ME_REDUCTION_MIN : info.reducer != ME_REDUCTION_NONE) ||
        info.map_dtype != ME_FLOAT64 || info.dtype != ME_FLOAT64 ||
        info.has_where || info.has_initial || info.has_axes || !info.partitionable ||
        !nworkers || nworkers > B2ND_EXEC_MAX_TASKS ||
        (raise_mask & ~(ME_FP_INVALID | ME_FP_DIVIDE | ME_FP_OVERFLOW | ME_FP_UNDERFLOW))) {
        return ME_ERR_UNSUPPORTED;
    }
    if (array2 && (!array2->sc || array2->sc->frame || array2->ndim != 1 ||
        array2->nitems != array->nitems || array2->sc->typesize != sizeof(double) ||
        (strcmp(array2->dtype, "=f8") && strcmp(array2->dtype, native_dtype)) ||
        array2->blocknitems <= 0 || array2->chunkshape[0] <= 0 ||
        array2->extchunknitems > INT32_MAX / (int64_t)sizeof(double) ||
        info.reduction || info.reducer != ME_REDUCTION_NONE || info.identity)) {
        return ME_ERR_UNSUPPORTED;
    }
    size_t block_bytes = (size_t)array->blocknitems * sizeof(double);
    int64_t current = array->sc->current_nchunk;
    int64_t current2 = array2 ? array2->sc->current_nchunk : 0;
    size_t chunk_bytes = (size_t)array->extchunknitems * sizeof(double);
    size_t nblocks = chunk_bytes / block_bytes;
    size_t capacity = BLOSC2_MAX_OVERHEAD + (nblocks * 36 > 128 ? nblocks * 36 : 128);
    const char *driver_mode = getenv("BLOSC2_BENCH_PREFILTER_DRIVER");
    bool static_driver = driver_mode && strcmp(driver_mode, "static") == 0;
    if (static_driver) {
        /* clevel=0 selects the existing contiguous static worker schedule.
         * The callback still writes the real destination directly and returns
         * the disposable sentinel, so the full-sized placeholder is neither
         * filled nor published. Its address range must nevertheless be valid. */
        capacity = chunk_bytes + BLOSC2_MAX_OVERHEAD;
        if (capacity > INT32_MAX) return ME_ERR_UNSUPPORTED;
    }
    context ctx = {.array = array, .kernel = kernel, .identity = info.identity,
                   .array2 = array2, .cache2 = true,
                   .destination = info.reduction ? NULL : output,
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
    const char *cache2 = getenv("BLOSC2_BENCH_SECONDARY_CACHE");
    if (cache2 && strcmp(cache2, "0") == 0) ctx.cache2 = false;
    const char *span_mode = getenv("BLOSC2_BENCH_SECONDARY_MODE");
    ctx.split2 = span_mode && strcmp(span_mode, "split") == 0;
    me_status load_status = ME_SUCCESS;
    if (array2) {
        /* In-memory chunks are borrowed once per invocation on the caller
         * thread. Workers never mutate shared schunk decoder/current state.
         * Frame-backed inputs remain outside this experiment's contract. */
        size_t chunks = (size_t)array2->sc->nchunks;
        ctx.encoded2 = calloc(chunks, sizeof(*ctx.encoded2));
        ctx.cbytes2 = calloc(chunks, sizeof(*ctx.cbytes2));
        ctx.free2 = calloc(chunks, sizeof(*ctx.free2));
        if (!ctx.encoded2 || !ctx.cbytes2 || !ctx.free2) abort();
        r->metadata_bytes += chunks * (sizeof(*ctx.encoded2) + sizeof(*ctx.cbytes2) + sizeof(*ctx.free2));
        for (size_t c = 0; c < chunks; c++) {
            ctx.cbytes2[c] = blosc2_schunk_get_chunk(array2->sc, (int64_t)c, &ctx.encoded2[c], &ctx.free2[c]);
            r->chunk_fetches++;
            int32_t nb = 0, cb = 0, bs = 0;
            if (ctx.cbytes2[c] < 0 || !ctx.encoded2[c] ||
                blosc2_cbuffer_sizes(ctx.encoded2[c], &nb, &cb, &bs) < 0 ||
                nb != array2->extchunknitems * (int64_t)sizeof(double) ||
                cb > ctx.cbytes2[c] || bs != array2->blocknitems * (int64_t)sizeof(double)) {
                load_status = ME_ERR_EVAL;
                break;
            }
        }
        r->decode_bytes += nworkers * (size_t)array2->blocknitems * sizeof(double);
        r->gather_bytes = ctx.split2 ? 0 : nworkers * block_bytes;
    }
    for (size_t w = 0; w < nworkers; w++) {
        blosc2_dparams dp = BLOSC2_DPARAMS_DEFAULTS;
        dp.nthreads = 1;
        ctx.workers[w].decoder = blosc2_create_dctx(dp);
        ctx.workers[w].input = malloc(block_bytes);
        ctx.workers[w].supported = true;
        if (array2) {
            ctx.workers[w].decoder2 = blosc2_create_dctx(dp);
            ctx.workers[w].input2 = ctx.split2 ? NULL : malloc(block_bytes);
            ctx.workers[w].block2 = malloc((size_t)array2->blocknitems * sizeof(double));
            ctx.workers[w].chunk2 = ctx.workers[w].index2 = SIZE_MAX;
            if (!ctx.workers[w].decoder2 || (!ctx.split2 && !ctx.workers[w].input2) ||
                !ctx.workers[w].block2) abort();
        }
        if (!ctx.workers[w].decoder || !ctx.workers[w].input) abort();
    }
    blosc2_prefilter_params params = {.user_data = &ctx, .output_is_disposable = true};
    blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
    cp.typesize = sizeof(double);
    cp.blocksize = (int32_t)block_bytes;
    cp.nthreads = (int16_t)nworkers;
    if (static_driver) cp.clevel = 0;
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
    status = load_status;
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
                if (!ctx.seen[b] || (!ctx.destination &&
                    !me_extrema_span(ME_FLOAT64, &ctx.partials[b], 1, acc, initialized, true, &acc))) {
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
        r->block_decodes += p->decodes + p->secondary_decodes;
        r->decoded_bytes += p->decodes * block_bytes +
                            p->secondary_decodes * (array2 ? (size_t)array2->blocknitems * sizeof(double) : 0);
        r->cache_hits += p->cache_hits;
        r->gathered_bytes += p->gathered_bytes;
        r->evaluations += p->evaluations;
        r->map_calls += p->jit_calls + p->interpreter_calls;
        r->jit_calls += p->jit_calls;
        r->interpreter_calls += p->interpreter_calls;
        r->failures += p->failures;
        r->tasks += p->evaluations != 0;
        r->flags |= p->flags;
        r->supported &= p->supported;
        free(p->input);
        blosc2_free_ctx(p->decoder);
        if (array2) {
            free(p->input2);
            free(p->block2);
            blosc2_free_ctx(p->decoder2);
        }
    }
    blosc2_free_ctx(compressor);
    free(ctx.workers);
    free(ctx.partials);
    free(ctx.seen);
    free(driver);
    free(placeholder);
    if (array2) {
        for (size_t c = 0; c < (size_t)array2->sc->nchunks; c++) {
            if (ctx.free2[c]) free(ctx.encoded2[c]);
        }
        free(ctx.encoded2);
        free(ctx.cbytes2);
        free(ctx.free2);
    }
    r->owned_scratch = r->decode_bytes + r->gather_bytes + r->metadata_bytes + r->driver_bytes;
    array->sc->current_nchunk = current;
    if (array2) array2->sc->current_nchunk = current2;
    if (status == ME_SUCCESS && (r->flags & raise_mask)) status = ME_ERR_EVAL;
    /* Map output is invocation-local at the Python boundary, but this private
     * prototype does not promise transactional caller-buffer writes on error. */
    if (status == ME_SUCCESS && !ctx.destination) memcpy(output, &acc, sizeof(acc));
    return status;
}

static me_status run_prefilter(const b2nd_exec_schedule *schedule, const b2nd_array_t *array,
                              size_t nworkers, unsigned raise_mask, size_t fail_block,
                              double *output, prefilter_min_report *r) {
    return run_prefilter_pair(schedule, array, NULL, nworkers, raise_mask, fail_block, output, r);
}

#ifndef B2ND_PREFILTER_MIN_EMBEDDED
static bool integer_capture;
static bool python_compression, python_defaults;
static bool map_output;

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
    if (map_output) {
        d.nnodes = 3;
        d.root = identity ? 0 : 2;
    }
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

static void map_contracts(bool jit) {
    map_output = true;
    for (int identity = 0; identity < 2; identity++) {
        b2nd_exec_plan *plan = prepare(jit, identity != 0);
        b2nd_exec_schedule *schedule = specialize(plan, 1027, 13);
        double values[1027], expected[1027], actual[1029];
        for (size_t i = 0; i < 1027; i++) values[i] = (double)i - 500;
        uint64_t snan = UINT64_C(0x7ff0000000001234);
        memcpy(values + 17, &snan, sizeof(snan));
        values[46] = -0.0;
        values[47] = INFINITY;
        b2nd_array_t *array = make_array(values, 1027, 47, 13);
        poison_padding(array);
        int64_t current = array->sc->current_nchunk;
        for (size_t workers = 1; workers <= 4; workers += 3) {
            const b2nd_array_t *inputs[] = {array};
            b2nd_exec_jobs jobs = {sizeof(jobs), workers, 1 << 20};
            b2nd_exec_storage_report reader;
            prefilter_min_report proto;
            me_error error = {0};
            assert(b2nd_exec_execute_arrays_ex(schedule, inputs, NULL, 1,
                (me_mut_buffer){expected, sizeof(expected)}, 0, 64 << 20, 1 << 20,
                &jobs, &reader, &error) == ME_SUCCESS);
            actual[0] = actual[1028] = -77;
            fenv_t caller;
            assert(fegetenv(&caller) == 0);
            assert(feraiseexcept(FE_DIVBYZERO) == 0);
            int flags_before = fetestexcept(FE_ALL_EXCEPT);
            assert(run_prefilter(schedule, array, workers, 0, SIZE_MAX,
                                 actual + 1, &proto) == ME_SUCCESS);
            assert(fetestexcept(FE_ALL_EXCEPT) == flags_before);
            assert(fesetenv(&caller) == 0);
            assert(!memcmp(expected, actual + 1, sizeof(expected)));
            assert(actual[0] == -77 && actual[1028] == -77);
            assert(proto.flags == reader.execution.fp.flags);
            /* The reader's direct identity copy does not collect FP status. */
            if (!identity) assert(proto.supported == reader.execution.fp.supported);
            assert(array->sc->current_nchunk == current);
            if (proto.flags & ME_FP_INVALID) {
                assert(run_prefilter(schedule, array, workers, ME_FP_INVALID,
                                     SIZE_MAX, actual + 1, &proto) == ME_ERR_EVAL);
            }
            assert(run_prefilter(schedule, array, workers, 0, 2,
                                 actual + 1, &proto) == ME_ERR_EVAL);
            assert(proto.failures == 1);
        }
        b2nd_free(array);
        b2nd_exec_schedule_free(schedule);
        b2nd_exec_plan_free(plan);
    }
    map_output = false;
}

static void pair_contracts(bool jit) {
    b2nd_exec_node nodes[3] = {0};
    for (size_t i = 0; i < 3; i++) {
        nodes[i].struct_size = sizeof(nodes[i]);
        nodes[i].id = (uint32_t)i;
        if (i < 2) {
            nodes[i].dtype = ME_FLOAT64;
            nodes[i].itemsize = sizeof(double);
        }
    }
    nodes[0].op = nodes[1].op = B2ND_EXEC_INPUT;
    nodes[1].slot = 1;
    nodes[2].op = B2ND_EXEC_ADD;
    nodes[2].nargs = 2;
    nodes[2].args[0] = 0; nodes[2].args[1] = 1;
    b2nd_exec_descriptor descriptor = {sizeof(descriptor), nodes, 3, 2, 2};
    b2nd_exec_options options = B2ND_EXEC_OPTIONS_INITIALIZER;
    options.execution = jit ? ME_EXEC_REQUIRE_JIT : ME_EXEC_INTERPRET;
    b2nd_exec_plan *plan = NULL;
    me_error error = {0};
    assert(b2nd_exec_prepare(&descriptor, &options, &plan, &error) == ME_SUCCESS);
    b2nd_exec_input_meta meta[] = {
        {ME_FLOAT64, sizeof(double), 1, {1027}},
        {ME_FLOAT64, sizeof(double), 1, {1027}}
    };
    b2nd_exec_schedule *schedule = NULL;
    assert(b2nd_exec_specialize(plan, meta, 2, 13, 26 * sizeof(double),
                               &schedule, &error) == ME_SUCCESS);
    double x[1027], y[1027], expected[1027], actual[1029];
    for (size_t i = 0; i < 1027; i++) {
        x[i] = (double)i - 500;
        y[i] = (double)i / 8;
    }
    uint64_t snan = UINT64_C(0x7ff0000000001234);
    /* In the seven-item secondary layout this sNaN is in a non-final
     * subspan: later clean calls must not erase its INVALID report. */
    memcpy(y + 14, &snan, sizeof(snan));
    uint64_t qnan = UINT64_C(0x7ff8000000005678);
    memcpy(y + 41, &qnan, sizeof(qnan));
    b2nd_array_t *a = make_array(x, 1027, 47, 13);
    poison_padding(a);
    const int32_t layouts[][2] = {{47, 13}, {64, 16}, {41, 7}};
    for (size_t layout = 0; layout < 3; layout++) {
        b2nd_array_t *b = make_array(y, 1027, layouts[layout][0], layouts[layout][1]);
        poison_padding(b);
        int64_t current_a = a->sc->current_nchunk, current_b = b->sc->current_nchunk;
        for (size_t workers = 1; workers <= 4; workers += 3) {
            const b2nd_array_t *inputs[] = {a, b};
            b2nd_exec_jobs jobs = {sizeof(jobs), workers, 1 << 20};
            b2nd_exec_storage_report reader;
            prefilter_min_report proto;
            assert(b2nd_exec_execute_arrays_ex(schedule, inputs, NULL, 2,
                (me_mut_buffer){expected, sizeof(expected)}, 0, 64 << 20, 1 << 20,
                &jobs, &reader, &error) == ME_SUCCESS);
            actual[0] = actual[1028] = -77;
            fenv_t caller;
            assert(fegetenv(&caller) == 0);
            assert(feraiseexcept(FE_DIVBYZERO) == 0);
            int flags = fetestexcept(FE_ALL_EXCEPT);
            assert(run_prefilter_pair(schedule, a, b, workers, 0, SIZE_MAX,
                                      actual + 1, &proto) == ME_SUCCESS);
            assert(fetestexcept(FE_ALL_EXCEPT) == flags);
            assert(fesetenv(&caller) == 0);
            assert(!memcmp(expected, actual + 1, sizeof(expected)));
            assert(actual[0] == -77 && actual[1028] == -77);
            assert(proto.flags == reader.execution.fp.flags);
            assert(proto.supported == reader.execution.fp.supported);
            assert(proto.flags & ME_FP_INVALID);
            assert(run_prefilter_pair(schedule, a, b, workers, ME_FP_INVALID, SIZE_MAX,
                                      actual + 1, &proto) == ME_ERR_EVAL);
            assert(a->sc->current_nchunk == current_a && b->sc->current_nchunk == current_b);
            const char *cache = getenv("BLOSC2_BENCH_SECONDARY_CACHE");
            const char *mode = getenv("BLOSC2_BENCH_SECONDARY_MODE");
            bool split = mode && strcmp(mode, "split") == 0;
            if (split) {
                assert(proto.gather_bytes == 0 && proto.gathered_bytes == 0);
                assert(proto.map_calls >= proto.evaluations);
                if (layout != 0) assert(proto.map_calls > proto.evaluations);
            }
            if (workers == 1 && layout != 0 && (!cache || strcmp(cache, "0") != 0)) {
                assert(proto.cache_hits > 0);
                if (!split) assert(proto.gathered_bytes > 0);
            }
            assert(run_prefilter_pair(schedule, a, b, workers, 0, 2,
                                      actual + 1, &proto) == ME_ERR_EVAL);
            assert(proto.failures == 1);
            assert(a->sc->current_nchunk == current_a && b->sc->current_nchunk == current_b);
        }
        /* Reject a missing secondary payload before any destination write,
         * without entering a callback or losing the caller's chunk state. */
        uint8_t *saved = b->sc->data[0];
        b->sc->data[0] = NULL;
        for (size_t i = 0; i < 1029; i++) actual[i] = -77;
        prefilter_min_report broken;
        assert(run_prefilter_pair(schedule, a, b, 1, 0, SIZE_MAX,
                                  actual + 1, &broken) == ME_ERR_EVAL);
        b->sc->data[0] = saved;
        for (size_t i = 0; i < 1029; i++) assert(actual[i] == -77);
        assert(broken.map_calls == 0);
        assert(a->sc->current_nchunk == current_a && b->sc->current_nchunk == current_b);
        b2nd_free(b);
    }
    b2nd_free(a);
    b2nd_exec_schedule_free(schedule);
    b2nd_exec_plan_free(plan);
}

static void reject_moments(void) {
    /* Moments use reducer=NONE internally, but still have scalar output.
     * They must not enter the prototype's direct elementwise-output branch. */
    b2nd_exec_node nodes[2] = {0};
    for (size_t i = 0; i < 2; i++) {
        nodes[i].struct_size = sizeof(nodes[i]);
        nodes[i].id = (uint32_t)i;
    }
    nodes[0].op = B2ND_EXEC_INPUT;
    nodes[0].dtype = ME_FLOAT64;
    nodes[0].itemsize = sizeof(double);
    nodes[1].op = B2ND_EXEC_VAR;
    nodes[1].nargs = 1;
    b2nd_exec_descriptor d = {sizeof(d), nodes, 2, 1, 1};
    b2nd_exec_options options = B2ND_EXEC_OPTIONS_INITIALIZER;
    options.execution = ME_EXEC_INTERPRET;
    b2nd_exec_plan *plan = NULL;
    me_error error = {0};
    assert(b2nd_exec_prepare(&d, &options, &plan, &error) == ME_SUCCESS);
    b2nd_exec_schedule *schedule = specialize(plan, 17, 13);
    double values[17] = {0}, output = -77;
    b2nd_array_t *array = make_array(values, 17, 9, 4);
    prefilter_min_report report;
    assert(run_prefilter(schedule, array, 1, 0, SIZE_MAX, &output, &report) == ME_ERR_UNSUPPORTED);
    assert(output == -77 && report.evaluations == 0);
    b2nd_free(array);
    b2nd_exec_schedule_free(schedule);
    b2nd_exec_plan_free(plan);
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
    if (argc == 1) {
        reject_moments();
        map_contracts(false);
        map_contracts(true);
        pair_contracts(false);
        pair_contracts(true);
    }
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
