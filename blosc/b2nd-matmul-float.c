/* Copyright (c) 2026 Blosc Development Team. BSD 3-Clause. */
#include "b2nd_matmul.h"
#include "b2nd-blas.h"
#include "b2nd-private.h"
#include "blosc-checked.h"
#include "blosc-parallel.h"
#include "context.h"
#include "frame.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#define MATMUL_TILE 256
#define MATMUL_INNER 512
#define MATMUL_WORKERS 32

typedef struct {
  b2nd_matmul_source source;
  b2nd_field_reader_t *reader;
} matrix_reader;

typedef struct {
  matrix_reader left, right;
  b2nd_array_t *out;
  uint8_t *scratch, *a, *b, *c, *logical, *physical, *encoded;
  blosc2_context *compressor;
  int64_t row, col, rows, cols, inner;
  int width, backend, status, cbytes, tile_m, tile_n, tile_k;
  size_t calls, gathered;
} matrix_job;

static int float_width(const b2nd_array_t *a) {
  if (!a || !a->sc || !a->dtype || a->ndim != 2 || a->dtype_format != DTYPE_NUMPY_FORMAT)
    return 0;
  const uint16_t one = 1;
  const char *d = a->dtype;
  if (*d == '=' || *d == (*(const uint8_t *)&one ? '<' : '>')) ++d;
  if (strlen(d) != 2 || *d != 'f' || (d[1] != '4' && d[1] != '8') ||
      d[1] - '0' != a->sc->typesize) return 0;
  return a->sc->typesize;
}

static bool source_valid(b2nd_matmul_source *s, int width) {
  if (s->array) {
    if (float_width(s->array) != width) return false;
    memcpy(s->shape, s->array->shape, sizeof(s->shape));
    s->typesize = width;
  }
  int64_t items;
  return s->typesize == width &&
      blosc2_checked_mul_i64_nonneg(s->shape[0], s->shape[1], &items) &&
      (uint64_t)items <= SIZE_MAX / (size_t)width &&
      (s->array ? items == s->array->nitems :
          (!items || s->data) && (size_t)items * width <= s->nbytes);
}

static bool aliases(const b2nd_array_t *a, const b2nd_array_t *out) {
  if (!a) return false;
  if (a->sc == out->sc) return true;
  const char *x = a->sc->storage->urlpath, *y = out->sc->storage->urlpath;
  return x && y && strcmp(x, y) == 0;
}

static bool native_storage(const b2nd_array_t *a) {
  if (!a) return true;
  blosc2_dparams dp;
  if (a->sc->compcode > BLOSC_ZSTD ||
      blosc2_ctx_get_dparams(a->sc->dctx, &dp) < 0 || dp.postfilter) return false;
  for (int i = 0; i < BLOSC2_MAX_FILTERS; ++i)
    if (a->sc->filters[i] > BLOSC_DELTA) return false;
  const blosc2_frame_s *f = (const blosc2_frame_s *)a->sc->frame;
  return !f || (!f->locking && f->schunk == a->sc);
}

static int read_panel(matrix_reader *r, int64_t row, int64_t col, int rows, int cols,
                        void *dst, int width) {
  if (col == 0 && cols == r->source.shape[1]) {
    size_t start = (size_t)row*cols, count = (size_t)rows*cols;
    if (r->reader) return b2nd_field_reader_read_range(r->reader, start, count, dst, count*width);
    memcpy(dst, (const uint8_t *)r->source.data+start*width, count*width);
    return 0;
  }
  for (int i = 0; i < rows; ++i) {
    size_t start = (size_t)(row+i)*(size_t)r->source.shape[1]+(size_t)col;
    uint8_t *target = (uint8_t *)dst+(size_t)i*cols*width;
    if (!r->reader) memcpy(target, (const uint8_t *)r->source.data+start*width, (size_t)cols*width);
    else {
      int rc = b2nd_field_reader_read_range(r->reader, start, (size_t)cols, target, (size_t)cols*width);
      if (rc < 0) return rc;
    }
  }
  return 0;
}

static void matrix_chunk(void *opaque) {
  matrix_job *job = opaque;
  b2nd_array_t *out = job->out;
  int width = job->width;
  int previous = b2nd_blas_thread_enter(job->backend);
  if (previous < 0) { job->status = BLOSC2_ERROR_FAILURE; return; }
  job->status = 0;
  job->calls = job->gathered = 0;
  memset(job->logical, 0, (size_t)(job->rows*job->cols*width));
  for (int64_t row = 0; row < job->rows; row += job->tile_m) {
    int m = (int)(job->rows-row < job->tile_m ? job->rows-row : job->tile_m);
    for (int64_t col = 0; col < job->cols; col += job->tile_n) {
      int n = (int)(job->cols-col < job->tile_n ? job->cols-col : job->tile_n);
      memset(job->c, 0, (size_t)m*n*width);
      for (int64_t inner = 0; inner < job->inner; inner += job->tile_k) {
        int k = (int)(job->inner-inner < job->tile_k ? job->inner-inner : job->tile_k);
        job->status = read_panel(&job->left, job->row+row, inner, m, k, job->a, width);
        if (job->status < 0) goto done;
        job->status = read_panel(&job->right, inner, job->col+col, k, n, job->b, width);
        if (job->status < 0) goto done;
        b2nd_blas_multiply(job->backend, width, m, k, n, job->a, job->b, job->c);
        job->calls++;
        job->gathered += ((size_t)m*k+(size_t)k*n)*width;
      }
      for (int i = 0; i < m; ++i)
        memcpy(job->logical + ((size_t)(row+i)*job->cols+col)*width,
            job->c + (size_t)i*n*width, (size_t)n*width);
    }
  }
  memset(job->physical, 0, (size_t)out->sc->chunksize);
  int64_t shape[2] = {job->rows, job->cols};
  int64_t blockshape[2] = {out->blockshape[0], out->blockshape[1]}, zero[2] = {0};
  int64_t block_cols = out->extchunkshape[1] / out->blockshape[1];
  for (int64_t block = 0; block < out->extchunknitems / out->blocknitems; ++block) {
    int64_t start[2] = {(block / block_cols)*out->blockshape[0],
                         (block % block_cols)*out->blockshape[1]};
    int64_t stop[2] = {start[0]+blockshape[0], start[1]+blockshape[1]};
    if (stop[0] > shape[0]) stop[0] = shape[0];
    if (stop[1] > shape[1]) stop[1] = shape[1];
    if (start[0] >= stop[0] || start[1] >= stop[1]) continue;
    job->status = b2nd_copy_buffer2(2, width, job->logical, shape, start, stop,
        job->physical + (size_t)block*out->blocknitems*width, blockshape, zero);
    if (job->status < 0) goto done;
  }
  job->cbytes = blosc2_compress_ctx(job->compressor, job->physical, out->sc->chunksize,
      job->encoded, out->sc->chunksize+BLOSC2_MAX_OVERHEAD);
  if (job->cbytes <= 0) job->status = job->cbytes < 0 ? job->cbytes : BLOSC2_ERROR_FAILURE;
done:
  b2nd_blas_thread_leave(job->backend, previous);
}

int b2nd_matmul_float(const b2nd_matmul_source *left, const b2nd_matmul_source *right,
    b2nd_array_t *out, const b2nd_matmul_options *options, b2nd_matmul_report *report) {
  b2nd_matmul_report result = {0};
  if (report) *report = result;
  if (!left || !right || (options && options->nthreads < 0)) return BLOSC2_ERROR_INVALID_PARAM;
  int width = float_width(out);
  b2nd_matmul_source sources[2] = {*left, *right};
  if (!width || !source_valid(&sources[0], width) || !source_valid(&sources[1], width) ||
      sources[0].shape[1] != sources[1].shape[0] ||
      sources[0].shape[0] != out->shape[0] || sources[1].shape[1] != out->shape[1] ||
      aliases(sources[0].array, out) || aliases(sources[1].array, out))
    return BLOSC2_ERROR_INVALID_PARAM;
  int64_t logical;
  if (!blosc2_checked_mul_i64_nonneg(out->shape[0], out->shape[1], &logical) ||
      logical != out->nitems) return BLOSC2_ERROR_INVALID_PARAM;
  if (!logical) {
    result.gemv = out->shape[0] == 1 || out->shape[1] == 1;
    if (report) *report = result;
    return 0;
  }
  blosc2_cparams cp;
  if (!native_storage(sources[0].array) || !native_storage(sources[1].array) ||
      blosc2_ctx_get_cparams(out->sc->cctx, &cp) < 0 || cp.prefilter || cp.use_dict ||
      cp.compcode2 || cp.compcode > BLOSC_ZSTD || cp.tuner_id != BLOSC_STUNE || cp.instr_codec ||
      cp.typesize != width) return 1;
  for (int i = 0; i < BLOSC2_MAX_FILTERS; ++i) if (cp.filters[i] > BLOSC_DELTA) return 1;
  const blosc2_frame_s *frame = (const blosc2_frame_s *)out->sc->frame;
  if (frame && (frame->locking || frame->schunk != out->sc)) return 1;
  int threads = options && options->nthreads ? options->nthreads : cp.nthreads;
  if (threads < 1) return BLOSC2_ERROR_INVALID_PARAM;
  if (out->chunkshape[0] <= 0 || out->chunkshape[1] <= 0 || out->sc->chunksize <= 0 ||
      out->sc->chunksize > BLOSC2_MAX_BUFFERSIZE || out->blocknitems <= 0 ||
      out->blocknitems > INT32_MAX / width ||
      out->extchunknitems != out->sc->chunksize / width) return BLOSC2_ERROR_INVALID_PARAM;
  int64_t physical = 1, chunksize = 1, blocksize = 1;
  for (int d = 0; d < 2; ++d) {
    if (out->blockshape[d] <= 0) return BLOSC2_ERROR_INVALID_PARAM;
    int64_t blocks = 1+((int64_t)out->chunkshape[d]-1)/out->blockshape[d], extent;
    if (!blosc2_checked_mul_i64_nonneg(blocks, out->blockshape[d], &extent) ||
        extent != out->extchunkshape[d] ||
        !blosc2_checked_mul_i64_nonneg(physical, extent, &physical) ||
        !blosc2_checked_mul_i64_nonneg(chunksize, out->chunkshape[d], &chunksize) ||
        !blosc2_checked_mul_i64_nonneg(blocksize, out->blockshape[d], &blocksize))
      return BLOSC2_ERROR_INVALID_PARAM;
  }
  if (physical != out->extchunknitems || chunksize != out->chunknitems ||
      blocksize != out->blocknitems || out->sc->chunksize % width)
    return BLOSC2_ERROR_INVALID_PARAM;
  int64_t grid[2] = {1+(out->shape[0]-1)/out->chunkshape[0],
                      1+(out->shape[1]-1)/out->chunkshape[1]}, tasks;
  if (!blosc2_checked_mul_i64_nonneg(grid[0], grid[1], &tasks) || tasks != out->sc->nchunks)
    return BLOSC2_ERROR_INVALID_PARAM;
  size_t budget = options && options->max_scratch_bytes ? options->max_scratch_bytes : 64*1024*1024;
  int tile_m = out->shape[1] == 1 ? MATMUL_INNER : MATMUL_TILE;
  int tile_n = out->shape[0] == 1 ? MATMUL_INNER : MATMUL_TILE;
  if (tile_m > out->chunkshape[0]) tile_m = out->chunkshape[0];
  if (tile_n > out->chunkshape[1]) tile_n = out->chunkshape[1];
  if (tile_m > out->shape[0]) tile_m = (int)out->shape[0];
  if (tile_n > out->shape[1]) tile_n = (int)out->shape[1];
  int tile_k = out->shape[0] == 1 || out->shape[1] == 1 ? MATMUL_INNER : MATMUL_TILE;
  if (sources[0].shape[1] < tile_k) tile_k = (int)sources[0].shape[1];
  size_t panels = ((size_t)tile_m*tile_k+(size_t)tile_k*tile_n+(size_t)tile_m*tile_n)*width;
  size_t buffers;
  if (!blosc2_checked_mul_size(3, (size_t)out->sc->chunksize, &buffers) ||
      !blosc2_checked_add_size(buffers, BLOSC2_MAX_OVERHEAD+panels, &buffers))
    return BLOSC2_ERROR_INVALID_PARAM;
  size_t cache_min[2] = {0}, minimum;
  if (!blosc2_checked_add_size(buffers, 65536, &minimum)) return BLOSC2_ERROR_INVALID_PARAM;
  for (int i = 0; i < 2; ++i) if (sources[i].array && sources[i].array->nitems) {
    if (sources[i].array->sc->chunksize <= 0) return BLOSC2_ERROR_INVALID_PARAM;
    cache_min[i] = (size_t)sources[i].array->sc->chunksize;
    if (cache_min[i] > SIZE_MAX-minimum) return BLOSC2_ERROR_INVALID_PARAM;
    minimum += cache_min[i];
  }
  if (minimum > budget) return 1;
  size_t workers = (size_t)threads < MATMUL_WORKERS ? (size_t)threads : MATMUL_WORKERS;
  if (workers > (uint64_t)tasks) workers = (size_t)tasks;
  if (workers > budget/minimum) workers = budget/minimum;
  result.backend = b2nd_blas_admit(b2nd_get_selected_matmul_backend(), threads, &workers);
  result.workers = workers;
  result.gemv = out->shape[0] == 1 || out->shape[1] == 1;
  matrix_job jobs[MATMUL_WORKERS] = {0};
  blosc2_pthread_mutex_t locks[2];
  bool lock_live[2] = {false};
  int rc = 0;
  result.scratch_bytes = sizeof(jobs) + sizeof(locks);
  cp.nthreads = 1;
  cp.blocksize = (int32_t)(out->blocknitems*width);
  for (int i = 0; i < 2; ++i) if (sources[i].array) {
    if (blosc2_pthread_mutex_init(&locks[i], NULL)) { rc = BLOSC2_ERROR_FAILURE; goto done; }
    lock_live[i] = true;
  }
  for (size_t i = 0; i < workers; ++i) {
    matrix_job *j = &jobs[i];
    j->out = out; j->width = width; j->backend = result.backend;
    j->inner = sources[0].shape[1];
    j->tile_m = tile_m; j->tile_n = tile_n; j->tile_k = tile_k;
    j->scratch = malloc(buffers);
    j->compressor = blosc2_create_cctx(cp);
    if (!j->scratch || !j->compressor) { rc = BLOSC2_ERROR_MEMORY_ALLOC; goto done; }
    if (j->compressor->nthreads != 1 || j->compressor->blocksize != cp.blocksize) { rc = 1; goto done; }
    j->a = j->scratch;
    j->b = j->a + (size_t)tile_m*tile_k*width;
    j->c = j->b + (size_t)tile_k*tile_n*width;
    j->logical = j->scratch + panels;
    j->physical = j->logical + out->sc->chunksize;
    j->encoded = j->physical + out->sc->chunksize;
    result.scratch_bytes += buffers;
    matrix_reader *readers[2] = {&j->left, &j->right};
    size_t extra = (budget/workers-minimum)/2;
    for (int s = 0; s < 2; ++s) {
      readers[s]->source = sources[s];
      if (!sources[s].array) continue;
      size_t cache = cache_min[s] + extra;
      if (cache_min[s] && cache/cache_min[s] > 256) cache = cache_min[s]*256;
      rc = b2nd_field_reader_open(sources[s].array, 0, (size_t)width, cache, &readers[s]->reader);
      if (rc < 0) goto done;
      rc = b2nd_field_reader_private_decoder(readers[s]->reader);
      if (rc < 0) goto done;
      int lock = s == 1 && sources[0].array && sources[0].array->sc == sources[1].array->sc ? 0 : s;
      b2nd_field_reader_set_fetch_lock(readers[s]->reader, &locks[lock]);
      size_t allocated = b2nd_field_reader_cache_bytes(readers[s]->reader);
      result.cache_bytes += allocated;
      result.scratch_bytes += allocated + b2nd_field_reader_metadata_bytes(readers[s]->reader);
    }
  }
  if (result.scratch_bytes > budget) { rc = 1; goto done; }
  for (int64_t base = 0; base < tasks;) {
    size_t count = (uint64_t)(tasks-base) < workers ? (size_t)(tasks-base) : workers;
    for (size_t i = 0; i < count; ++i) {
      matrix_job *j = &jobs[i];
      j->row = ((base+(int64_t)i)/grid[1])*out->chunkshape[0];
      j->col = ((base+(int64_t)i)%grid[1])*out->chunkshape[1];
      j->rows = out->shape[0]-j->row < out->chunkshape[0] ? out->shape[0]-j->row : out->chunkshape[0];
      j->cols = out->shape[1]-j->col < out->chunkshape[1] ? out->shape[1]-j->col : out->chunkshape[1];
    }
    rc = blosc2_run_parallel((int16_t)count, matrix_chunk, sizeof(*jobs), jobs);
    if (rc < 0) goto done;
    for (size_t i = 0; i < count; ++i) if (jobs[i].status < 0) { rc = jobs[i].status; goto done; }
    for (size_t i = 0; i < count; ++i) {
      int64_t updated = blosc2_schunk_update_chunk(out->sc, base+(int64_t)i, jobs[i].encoded, true);
      if (updated < 0) { rc = (int)updated; goto done; }
      result.tasks++; result.kernel_calls += jobs[i].calls; result.gathered_bytes += jobs[i].gathered;
    }
    base += (int64_t)count;
  }
done:
  for (size_t i = 0; i < workers; ++i) {
    matrix_reader *readers[2] = {&jobs[i].left, &jobs[i].right};
    for (int s = 0; s < 2; ++s) {
      size_t decodes = b2nd_field_reader_decodes(readers[s]->reader);
      result.decodes += decodes;
      result.decoded_bytes += decodes*cache_min[s];
      b2nd_field_reader_free(readers[s]->reader);
    }
    if (jobs[i].compressor) blosc2_free_ctx(jobs[i].compressor);
    free(jobs[i].scratch);
  }
  for (int i = 0; i < 2; ++i) if (lock_live[i]) blosc2_pthread_mutex_destroy(&locks[i]);
  if (report) *report = result;
  return rc;
}
