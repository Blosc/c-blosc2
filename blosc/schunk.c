/*********************************************************************
  Blosc - Blocked Shuffling and Compression Library

  Copyright (c) 2021  Blosc Development Team <blosc@blosc.org>
  https://blosc.org
  License: BSD 3-Clause (see LICENSE.txt)

  See LICENSE.txt for details about copyright and rights to use.
**********************************************************************/

#include "frame.h"
#include "prefetch.h"
#include "schunk-private.h"
#include "stune.h"
#include "blosc-private.h"
#include "blosc-checked.h"
#include "context.h"
#include "blosc2/tuners-registry.h"
#include "blosc2.h"

#if defined(_WIN32)
#include <windows.h>
#include <direct.h>
#include <malloc.h>
#define mkdir(D, M) _mkdir(D)
#else
#include <unistd.h>
#endif  /* _WIN32 */

#include <sys/stat.h>

#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* If C11 is supported, use it's built-in aligned allocation. */
#if __STDC_VERSION__ >= 201112L
  #include <stdalign.h>
#endif

static int schunk_get_chunk_flags2(blosc2_schunk *schunk, int64_t nchunk, uint8_t *chunk_flags2);

/* Byte range that the items [start, stop) of `schunk` cover, when it fits in an int64
   and inside the bytes stored in the super-chunk.
   The slice readers and writers used to compute it with plain multiplications, which
   overflowed (undefined behaviour, and a negative or wrapped length afterwards) for item
   indexes close to INT64_MAX.  Callers must have checked typesize > 0 already. */
static int slice_byte_range(const blosc2_schunk *schunk, int64_t start, int64_t stop,
                            int64_t *byte_start, int64_t *byte_stop, int64_t *slice_nbytes) {
  int64_t first, last;
  if (!blosc2_checked_mul_i64_nonneg(start, (int64_t) schunk->typesize, &first) ||
      !blosc2_checked_mul_i64_nonneg(stop, (int64_t) schunk->typesize, &last) || last < first) {
    BLOSC_TRACE_ERROR("The slice [%" PRId64 ", %" PRId64 ") does not fit in the byte range of the "
                      "super-chunk.", start, stop);
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  /* Past the stored data there is nothing to read or update: the readers would fail at
     the first missing chunk, the writers after updating the chunks before it, and the
     chunk index would be sized by `stop` alone (8 GiB for stop = 2^30 and 1-byte chunks). */
  if (last > schunk->nbytes) {
    BLOSC_TRACE_ERROR("The slice [%" PRId64 ", %" PRId64 ") ends past the %" PRId64 " bytes of "
                      "the super-chunk.", start, stop, schunk->nbytes);
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  if (byte_start != NULL) {
    *byte_start = first;
  }
  if (byte_stop != NULL) {
    *byte_stop = last;
  }
  if (slice_nbytes != NULL) {
    *slice_nbytes = last - first;
  }
  return BLOSC2_ERROR_SUCCESS;
}

/* Add one chunk to the byte counters of `schunk`, refusing to wrap.  The counters of
   a super-chunk opened from a frame start at the values in its header, which come
   from the file, so an addition can overflow (undefined behaviour, and a negative
   counter that later sizes buffers and chunk offsets). */
static int schunk_counters_add_chunk(blosc2_schunk *schunk, int32_t chunk_nbytes,
                                     int64_t chunk_cbytes) {
  int64_t nbytes = 0;
  int64_t cbytes = 0;
  if (!blosc2_checked_add_i64_nonneg(schunk->nbytes, (int64_t) chunk_nbytes, &nbytes) ||
      !blosc2_checked_add_i64_nonneg(schunk->cbytes, chunk_cbytes, &cbytes)) {
    BLOSC_TRACE_ERROR("The sizes of the super-chunk overflow when adding a chunk of "
                      "%d bytes.", chunk_nbytes);
    return BLOSC2_ERROR_DATA;  // the callers report it as an append or an insert error
  }
  schunk->nbytes = nbytes;
  schunk->cbytes = cbytes;
  return BLOSC2_ERROR_SUCCESS;
}

/* Replace the counted sizes of one chunk of `schunk` (or remove it, with new sizes
   0), refusing to wrap or leave a negative counter.  As with appending, the old
   counters may come from a frame header, so the deltas cannot be applied with
   plain signed arithmetic. */
static int schunk_counters_replace_chunk(blosc2_schunk *schunk,
                                         int32_t old_nbytes, int64_t old_cbytes,
                                         int32_t new_nbytes, int64_t new_cbytes) {
  int64_t nbytes = 0;
  int64_t cbytes = 0;
  if (!blosc2_checked_add_i64(schunk->nbytes, (int64_t) new_nbytes - old_nbytes, &nbytes) ||
      nbytes < 0 ||
      !blosc2_checked_add_i64(schunk->cbytes, new_cbytes - old_cbytes, &cbytes) ||
      cbytes < 0) {
    BLOSC_TRACE_ERROR("The sizes of the super-chunk overflow when replacing a chunk of "
                      "%d bytes.", old_nbytes);
    return BLOSC2_ERROR_DATA;
  }
  schunk->nbytes = nbytes;
  schunk->cbytes = cbytes;
  return BLOSC2_ERROR_SUCCESS;
}


static int validate_nchunk(blosc2_schunk *schunk, int64_t nchunk, bool allow_end, const char *func_name) {
  if (nchunk < 0) {
    BLOSC_TRACE_ERROR("nchunk ('%" PRId64 "') is negative in %s.", nchunk, func_name);
    return BLOSC2_ERROR_INVALID_PARAM;
  }

  if (allow_end) {
    if (nchunk > schunk->nchunks) {
      BLOSC_TRACE_ERROR("nchunk ('%" PRId64 "') is out of range [0, %" PRId64 "] in %s.",
                        nchunk, schunk->nchunks, func_name);
      return BLOSC2_ERROR_INVALID_PARAM;
    }
  }
  else {
    if (nchunk >= schunk->nchunks) {
      BLOSC_TRACE_ERROR("nchunk ('%" PRId64 "') exceeds the number of chunks "
                        "('%" PRId64 "') in %s.", nchunk, schunk->nchunks, func_name);
      return BLOSC2_ERROR_INVALID_PARAM;
    }
  }

  return BLOSC2_ERROR_SUCCESS;
}


/* Get the cparams associated with a super-chunk */
int blosc2_schunk_get_cparams(blosc2_schunk *schunk, blosc2_cparams **cparams) {
  *cparams = calloc(1, sizeof(blosc2_cparams));
  (*cparams)->schunk = schunk;
  for (int i = 0; i < BLOSC2_MAX_FILTERS; i++) {
    (*cparams)->filters[i] = schunk->filters[i];
    (*cparams)->filters_meta[i] = schunk->filters_meta[i];
  }
  (*cparams)->compcode = schunk->compcode;
  (*cparams)->compcode_meta = schunk->compcode_meta;
  (*cparams)->clevel = schunk->clevel;
  (*cparams)->typesize = schunk->typesize;
  (*cparams)->blocksize = schunk->blocksize;
  (*cparams)->splitmode = schunk->splitmode;
  (*cparams)->use_dict = schunk->use_dict;
  if (schunk->cctx == NULL) {
    (*cparams)->nthreads = blosc2_get_nthreads();
  }
  else {
    (*cparams)->nthreads = (int16_t)schunk->cctx->nthreads;
  }
  return 0;
}


/* Get the dparams associated with a super-chunk */
int blosc2_schunk_get_dparams(blosc2_schunk *schunk, blosc2_dparams **dparams) {
  *dparams = calloc(1, sizeof(blosc2_dparams));
  (*dparams)->schunk = schunk;
  if (schunk->dctx == NULL) {
    (*dparams)->nthreads = blosc2_get_nthreads();
  }
  else {
    (*dparams)->nthreads = schunk->dctx->nthreads;
  }
  return 0;
}


int update_schunk_properties(struct blosc2_schunk* schunk) {
  blosc2_cparams* cparams = schunk->storage->cparams;
  blosc2_dparams* dparams = schunk->storage->dparams;

  for (int i = 0; i < BLOSC2_MAX_FILTERS; i++) {
    schunk->filters[i] = cparams->filters[i];
    schunk->filters_meta[i] = cparams->filters_meta[i];
  }
  schunk->compcode = cparams->compcode;
  schunk->compcode_meta = cparams->compcode_meta;
  schunk->clevel = cparams->clevel;
  schunk->splitmode = cparams->splitmode;
  schunk->use_dict = (uint8_t)cparams->use_dict;
  schunk->typesize = cparams->typesize;
  schunk->blocksize = cparams->blocksize;
  schunk->chunksize = -1;
  schunk->flags2 = 0;
  schunk->tuner_params = cparams->tuner_params;
  schunk->tuner_id = cparams->tuner_id;
  if (cparams->tuner_id == BLOSC_BTUNE) {
    cparams->use_dict = 0;
  }
  /* The compression context */
  if (schunk->cctx != NULL) {
    blosc2_free_ctx(schunk->cctx);
  }
  cparams->schunk = schunk;
  schunk->cctx = blosc2_create_cctx(*cparams);
  if (schunk->cctx == NULL) {
    BLOSC_TRACE_ERROR("Could not create compression ctx");
    return BLOSC2_ERROR_NULL_POINTER;
  }

  /* The decompression context */
  if (schunk->dctx != NULL) {
    blosc2_free_ctx(schunk->dctx);
  }
  dparams->schunk = schunk;
  schunk->dctx = blosc2_create_dctx(*dparams);
  if (schunk->dctx == NULL) {
    BLOSC_TRACE_ERROR("Could not create decompression ctx");
    return BLOSC2_ERROR_NULL_POINTER;
  }

  return BLOSC2_ERROR_SUCCESS;
}


static bool file_exists (char *filename) {
  struct stat   buffer;
  return (stat (filename, &buffer) == 0);
}


/* Create a new super-chunk */
blosc2_schunk* blosc2_schunk_new(blosc2_storage *storage) {
  blosc2_schunk* schunk = calloc(1, sizeof(blosc2_schunk));
  schunk->version = 0;     /* pre-first version */
  schunk->view = false;  /* not a view by default */

  // Get the storage with proper defaults
  schunk->storage = get_new_storage(storage, &BLOSC2_CPARAMS_DEFAULTS, &BLOSC2_DPARAMS_DEFAULTS, &BLOSC2_IO_DEFAULTS);
  // Update the (local variable) storage
  storage = schunk->storage;

  char* tradeoff = getenv("BTUNE_TRADEOFF");
  if (tradeoff != NULL) {
    // If BTUNE_TRADEOFF passed, automatically use btune
    storage->cparams->tuner_id = BLOSC_BTUNE;
  }

  // ...and update internal properties
  if (update_schunk_properties(schunk) < 0) {
    BLOSC_TRACE_ERROR("Error when updating schunk properties");
    blosc2_schunk_free(schunk);
    return NULL;
  }

  if (!storage->contiguous && storage->urlpath != NULL){
    char* urlpath;
    char last_char = storage->urlpath[strlen(storage->urlpath) - 1];
    urlpath = malloc(strlen(storage->urlpath) + 1);
    strcpy(urlpath, storage->urlpath);
    if (last_char == '\\' || last_char == '/') {
      urlpath[strlen(storage->urlpath) - 1] = '\0';
    }
    // Create directory
    if (mkdir(urlpath, 0777) == -1) {
      BLOSC_TRACE_ERROR("Error during the creation of the directory, maybe it already exists.");
      free(urlpath);
      blosc2_schunk_free(schunk);
      return NULL;
    }
    // We want a sparse (directory) frame as storage
    blosc2_frame_s* frame = frame_new(urlpath);
    free(urlpath);
    if (frame == NULL) {
      BLOSC_TRACE_ERROR("Error creating sparse frame.");
      blosc2_schunk_free(schunk);
      return NULL;
    }
    frame->sframe = true;
    frame_set_locking(frame, schunk->storage->io);
    // Initialize frame (basically, encode the header)
    frame->schunk = schunk;
    int64_t frame_len = frame_from_schunk(schunk, frame);
    if (frame_len < 0) {
      BLOSC_TRACE_ERROR("Error during the conversion of schunk to frame.");
      frame_free(frame);
      blosc2_schunk_free(schunk);
      return NULL;
    }
    schunk->frame = (blosc2_frame*)frame;
  }
  if (storage->contiguous){
    // We want a contiguous frame as storage
    if (storage->urlpath != NULL) {
      if (file_exists(storage->urlpath)) {
        BLOSC_TRACE_ERROR("You are trying to overwrite an existing frame.  Remove it first!");
        blosc2_schunk_free(schunk);
        return NULL;
      }
    }
    blosc2_frame_s* frame = frame_new(storage->urlpath);
    if (frame == NULL) {
      BLOSC_TRACE_ERROR("Error creating contiguous frame.");
      blosc2_schunk_free(schunk);
      return NULL;
    }
    frame->sframe = false;
    frame_set_locking(frame, schunk->storage->io);
    // Initialize frame (basically, encode the header)
    frame->schunk = schunk;
    int64_t frame_len = frame_from_schunk(schunk, frame);
    if (frame_len < 0) {
      BLOSC_TRACE_ERROR("Error during the conversion of schunk to frame.");
      frame_free(frame);
      blosc2_schunk_free(schunk);
      return NULL;
    }
    schunk->frame = (blosc2_frame*)frame;
  }

  return schunk;
}


/* A new, empty super-chunk with `storage` and the metalayers of `schunk`: the
   first part of schunk_copy_impl().  Sets *chunks_as_is to whether the chunks of
   `schunk` can go into it as they are (else they have to be recompressed).
   `filters_force_recompression` as in schunk_copy_impl(). */
static blosc2_schunk* schunk_copy_skeleton(blosc2_schunk *schunk, const blosc2_storage *dest_storage,
                                           bool filters_force_recompression, bool *chunks_as_is) {
  // A copy, so that the defaults below do not end up in the caller's storage: a
  // pointer to the local cparams left there would dangle after the return
  blosc2_storage storage_ = *dest_storage;
  blosc2_storage *storage = &storage_;
  // Check if cparams are equals
  bool cparams_equal = true;
  blosc2_cparams cparams = {0};
  if (storage->cparams == NULL) {
    // When cparams are not specified, just use the same of schunk
    cparams.typesize = schunk->typesize;
    cparams.clevel = schunk->cctx->clevel;
    cparams.compcode = schunk->cctx->compcode;
    cparams.compcode_meta = schunk->cctx->compcode_meta;
    cparams.splitmode = schunk->cctx->splitmode;
    cparams.use_dict = schunk->cctx->use_dict;
    cparams.blocksize = schunk->cctx->blocksize;
    memcpy(cparams.filters, schunk->cctx->filters, BLOSC2_MAX_FILTERS);
    memcpy(cparams.filters_meta, schunk->cctx->filters_meta, BLOSC2_MAX_FILTERS);
    storage->cparams = &cparams;
  }
  else {
    cparams = *storage->cparams;
  }
  if (cparams.blocksize == 0) {
    // TODO: blocksize should be read from schunk->blocksize
    // For this, it should be updated during the first append
    // (or change API to make this a property during schunk creation).
    cparams.blocksize = schunk->cctx->blocksize;
  }

  if (cparams.typesize != schunk->typesize ||
      cparams.clevel != schunk->cctx->clevel ||
      cparams.compcode != schunk->cctx->compcode ||
      cparams.use_dict != schunk->cctx->use_dict ||
      cparams.blocksize != schunk->cctx->blocksize ||
      // In case of prefilters or postfilters, force their execution.
      (filters_force_recompression &&
       (schunk->cctx->prefilter != NULL || schunk->dctx->postfilter != NULL))) {
    cparams_equal = false;
  }
  for (int i = 0; i < BLOSC2_MAX_FILTERS; ++i) {
    if (cparams.filters[i] != schunk->cctx->filters[i] ||
        cparams.filters_meta[i] != schunk->cctx->filters_meta[i]) {
      cparams_equal = false;
    }
  }

  // Create new schunk
  blosc2_schunk *new_schunk = blosc2_schunk_new(storage);
  if (new_schunk == NULL) {
    BLOSC_TRACE_ERROR("Can not create a new schunk");
    return NULL;
  }
  // Set the chunksize for the schunk, as it cannot be derived from storage
  new_schunk->chunksize = schunk->chunksize;
  new_schunk->flags2 = schunk->flags2;

  // Copy metalayers
  for (int nmeta = 0; nmeta < schunk->nmetalayers; ++nmeta) {
    blosc2_metalayer *meta = schunk->metalayers[nmeta];
    if (blosc2_meta_add(new_schunk, meta->name, meta->content, meta->content_len) < 0) {
      BLOSC_TRACE_ERROR("Can not add %s `metalayer`.", meta->name);
      blosc2_schunk_free(new_schunk);
      return NULL;
    }
  }

  *chunks_as_is = cparams_equal || (schunk->flags2 & BLOSC2_VL_BLOCKS) != 0;
  return new_schunk;
}


/* See blosc-private.h */
int schunk_copy_vlmetalayers(blosc2_schunk *schunk, blosc2_schunk *new_schunk, blosc2_cparams *cparams) {
  for (int nmeta = 0; nmeta < schunk->nvlmetalayers; ++nmeta) {
    uint8_t *content = NULL;
    int32_t content_len;
    char* name = schunk->vlmetalayers[nmeta]->name;
    if (blosc2_vlmeta_get(schunk, name, &content, &content_len) < 0) {
      // Passing the (previously uninitialized) content pointer forward ended
      // in a bogus free that aborted the process; bail out instead.
      BLOSC_TRACE_ERROR("Can not get %s `vlmetalayer`.", name);
      return BLOSC2_ERROR_FAILURE;
    }
    if (blosc2_vlmeta_add(new_schunk, name, content, content_len, cparams) < 0) {
      BLOSC_TRACE_ERROR("Can not add %s `vlmetalayer`.", name);
      free(content);
      return BLOSC2_ERROR_FAILURE;
    }
    free(content);
  }
  return BLOSC2_ERROR_SUCCESS;
}


/* A copy of a super-chunk.  With `filters_force_recompression`, a prefilter or
   postfilter of `schunk` forces decompressing and recompressing the chunks, so that
   the copy holds the data as read.  Without it, the filters force nothing, but chunks
   that are recompressed for other reasons (the cparams of `storage` differ from those
   of `schunk`) still go through the postfilter; see schunk_copy_as_stored(). */
static blosc2_schunk* schunk_copy_impl(blosc2_schunk *schunk, blosc2_storage *storage,
                                       bool filters_force_recompression) {
  if (schunk == NULL) {
    BLOSC_TRACE_ERROR("Can not copy a NULL `schunk`.");
    return NULL;
  }
  bool chunks_as_is;
  blosc2_schunk *new_schunk = schunk_copy_skeleton(schunk, storage, filters_force_recompression,
                                                   &chunks_as_is);
  if (new_schunk == NULL) {
    return NULL;
  }

  // Copy chunks
  blosc2_frame_s* new_frame = (blosc2_frame_s*)new_schunk->frame;
  if (chunks_as_is && new_frame != NULL && !new_frame->sframe) {
    // A contiguous frame takes all the chunks in one go
    if (frame_fill_from_schunk(new_frame, new_schunk, schunk) < 0) {
      BLOSC_TRACE_ERROR("Can not copy the chunks into the new frame.");
      goto error;
    }
  }
  else if (chunks_as_is) {
    for (int nchunk = 0; nchunk < schunk->nchunks; ++nchunk) {
      uint8_t *chunk;
      bool needs_free;
      int rc = blosc2_schunk_get_chunk(schunk, nchunk, &chunk, &needs_free);
      if (rc < 0) {
        BLOSC_TRACE_ERROR("Can not get the `chunk` %d.", nchunk);
        goto error;
      }
      rc = blosc2_schunk_append_chunk(new_schunk, chunk, !needs_free);
      if (rc < 0) {
        BLOSC_TRACE_ERROR("Can not append the `chunk` into super-chunk.");
        // A failed append leaves a chunk passed without a copy to us
        if (needs_free) {
          free(chunk);
        }
        goto error;
      }
    }
  } else {
    int32_t chunksize = schunk->chunksize == -1 ? 0 : schunk->chunksize;
    uint8_t *buffer = malloc(chunksize > 0 ? chunksize : 1);
    if (buffer == NULL) {
      BLOSC_TRACE_ERROR("Can not allocate memory for decompressing the chunks.");
      goto error;
    }
    for (int nchunk = 0; nchunk < schunk->nchunks; ++nchunk) {
      // The last chunk can be shorter
      int nbytes = blosc2_schunk_decompress_chunk(schunk, nchunk, buffer, chunksize);
      if (nbytes < 0) {
        BLOSC_TRACE_ERROR("Can not decompress the `chunk` %d.", nchunk);
        free(buffer);
        goto error;
      }
      if (blosc2_schunk_append_buffer(new_schunk, buffer, nbytes) < 0) {
        BLOSC_TRACE_ERROR("Can not append the `buffer` into super-chunk.");
        free(buffer);
        goto error;
      }
    }
    free(buffer);
  }

  if (schunk_copy_vlmetalayers(schunk, new_schunk, NULL) < 0) {
    goto error;
  }
  return new_schunk;

error:
  blosc2_schunk_free(new_schunk);
  return NULL;
}


/* Create a copy of a super-chunk */
blosc2_schunk* blosc2_schunk_copy(blosc2_schunk *schunk, blosc2_storage *storage) {
  return schunk_copy_impl(schunk, storage, true);
}


/* See blosc-private.h */
blosc2_schunk* schunk_copy_as_stored(blosc2_schunk *schunk, blosc2_storage *storage) {
  if (storage->cparams != NULL) {
    BLOSC_TRACE_ERROR("Copying the chunks as stored takes no cparams.");
    return NULL;
  }
  return schunk_copy_impl(schunk, storage, false);
}


/* Open an existing super-chunk that is on-disk (no copy is made). */
blosc2_schunk* blosc2_schunk_open_udio(const char* urlpath, const blosc2_io *udio) {
  return blosc2_schunk_open_offset_udio(urlpath, 0, udio);
}

// frame_from_file_offset()'s bootstrap read (path stat + header + trailer)
// happens before any lock is taken, so it can race a concurrent writer
// growing or rewriting the frame (e.g. a stat() size snapshot made stale by
// a header already advertising the writer's new, larger frame length) and
// fail outright instead of returning a frame to refresh under lock.  Under
// the locking contract such a failure is expected to be transient, so
// retry a bounded number of times with a short backoff before giving up;
// without locking requested this is the pre-existing single-attempt
// behavior (a concurrent writer without locking is already out of the SWMR
// contract).  Used for every bootstrap/re-read of the frame header in
// blosc2_schunk_open_offset_udio() below -- a compressed-size change on an
// in-place update can rewrite the frame layout just like growth does, so
// this race is not limited to append/resize.
static blosc2_frame_s* frame_from_file_offset_retrying(
    const char* urlpath, const blosc2_io *udio, int64_t offset, int max_attempts) {
  blosc2_frame_s* frame = NULL;
  for (int attempt = 0; attempt < max_attempts; attempt++) {
    frame = frame_from_file_offset(urlpath, udio, offset);
    if (frame != NULL || attempt + 1 == max_attempts) {
      break;
    }
#if defined(_WIN32)
    Sleep(1);
#else
    usleep(1000);
#endif
  }
  return frame;
}

blosc2_schunk* blosc2_schunk_open_offset_udio(const char* urlpath, int64_t offset, const blosc2_io *udio) {
  if (urlpath == NULL) {
    BLOSC_TRACE_ERROR("You need to supply a urlpath.");
    return NULL;
  }

  bool retry_on_race = frame_locking_requested(udio);
  const int max_attempts = retry_on_race ? 50 : 1;
  blosc2_frame_s* frame = frame_from_file_offset_retrying(urlpath, udio, offset, max_attempts);
  if (frame == NULL) {
    blosc2_io_cb *io_cb = blosc2_get_io_cb(udio->id);
    if (io_cb == NULL) {
        BLOSC_TRACE_ERROR("Error getting the input/output API");
        return NULL;
    }
    int rc = io_cb->destroy(udio->params);
    if (rc < 0) {
      BLOSC_TRACE_ERROR("Cannot destroy the input/output object.");
    }
    return NULL;
  }
  // Guard the initial read of the frame against concurrent writers
  if (frame_lock(frame, false) < 0) {
    frame_free(frame);
    return NULL;
  }
  if (frame->force_refresh) {
    // The bootstrap read in frame_from_file_offset() happened before the lock
    // acquisition above, so a writer may have mutated the frame in between
    // (the generation counter cannot tell a first acquisition from a raced
    // one, so this also triggers on every open of a previously-mutated frame;
    // one extra header read at open time is a fair price).  Re-read the frame
    // now, taking the fresh handle's own shared lock *before* releasing the
    // current one so that no writer can interleave.  Same transient race as
    // the bootstrap read above, so the same bounded retry applies.
    blosc2_frame_s* fresh = frame_from_file_offset_retrying(urlpath, udio, offset, max_attempts);
    int lock_rc = (fresh == NULL) ? BLOSC2_ERROR_FILE_READ : frame_lock(fresh, false);
    frame_free(frame);  // closing its lock fd releases the old shared lock
    if (fresh == NULL) {
      return NULL;
    }
    if (lock_rc < 0) {
      frame_free(fresh);
      return NULL;
    }
    // The re-read ran under a continuously-held shared lock, so it is
    // current: the seq mismatch of a first acquisition is not a mutation
    fresh->force_refresh = false;
    frame = fresh;
  }
  blosc2_schunk* schunk = frame_to_schunk(frame, false, udio);
  if (schunk == NULL) {
    BLOSC_TRACE_ERROR("Error converting frame to super-chunk");
    // frame_to_schunk() has already freed the frame on failure; closing its
    // lock fd released the OS lock, so no frame_unlock() here
    return NULL;
  }
  frame_unlock(frame);

  // Set the storage with proper defaults
  size_t pathlen = strlen(urlpath);
  schunk->storage->urlpath = malloc(pathlen + 1);
  strcpy(schunk->storage->urlpath, urlpath);
  schunk->storage->contiguous = !frame->sframe;

  return schunk;
}

blosc2_schunk* blosc2_schunk_open(const char* urlpath) {
  return blosc2_schunk_open_udio(urlpath, &BLOSC2_IO_DEFAULTS);
}

blosc2_schunk* blosc2_schunk_open_offset(const char* urlpath, int64_t offset) {
  return blosc2_schunk_open_offset_udio(urlpath, offset, &BLOSC2_IO_DEFAULTS);
}

int64_t blosc2_schunk_to_buffer(blosc2_schunk* schunk, uint8_t** dest, bool* needs_free) {
  blosc2_frame_s* frame;
  int64_t cframe_len;

  // Initialize defaults in case of errors
  *dest = NULL;
  *needs_free = false;

  if ((schunk->storage->contiguous == true) && (schunk->storage->urlpath == NULL)) {
    frame =  (blosc2_frame_s*)(schunk->frame);
    *dest = frame->cframe;
    cframe_len = frame->len;
    *needs_free = false;
  }
  else {
    // Copy to a contiguous storage
    blosc2_storage frame_storage = {.contiguous=true};
    blosc2_schunk* schunk_copy = schunk_copy_as_stored(schunk, &frame_storage);
    if (schunk_copy == NULL) {
      BLOSC_TRACE_ERROR("Error during the conversion of schunk to buffer.");
      return BLOSC2_ERROR_SCHUNK_COPY;
    }
    frame = (blosc2_frame_s*)(schunk_copy->frame);
    *dest = frame->cframe;
    cframe_len = frame->len;
    *needs_free = true;
    frame->avoid_cframe_free = true;
    blosc2_schunk_free(schunk_copy);
  }

  return cframe_len;

}


/* Convert a super-chunk into a contiguous frame in a buffer from the caller. */
int64_t blosc2_schunk_to_buffer_alloc(blosc2_schunk* schunk,
                                      uint8_t* (*alloc)(int64_t len, void* user_data), void* user_data) {
  if (schunk == NULL || alloc == NULL) {
    BLOSC_TRACE_ERROR("schunk and alloc cannot be NULL.");
    return BLOSC2_ERROR_NULL_POINTER;
  }
  if (schunk->frame == NULL || schunk->storage->urlpath != NULL) {
    // Anything but an in-memory frame: write the frame that blosc2_schunk_to_buffer()
    // would build straight into the destination
    blosc2_storage frame_storage = BLOSC2_STORAGE_DEFAULTS;
    frame_storage.contiguous = true;
    bool chunks_as_is;
    blosc2_schunk* skeleton = schunk_copy_skeleton(schunk, &frame_storage, false, &chunks_as_is);
    if (skeleton == NULL) {
      BLOSC_TRACE_ERROR("Error during the conversion of schunk to buffer.");
      return BLOSC2_ERROR_SCHUNK_COPY;
    }
    if (chunks_as_is) {
      // With no chunks yet, adding the vlmetalayers first gives the same frame
      int64_t len = schunk_copy_vlmetalayers(schunk, skeleton, NULL);
      if (len >= 0) {
        len = frame_fill_alloc((blosc2_frame_s*)skeleton->frame, skeleton, schunk, alloc, user_data);
      }
      blosc2_schunk_free(skeleton);
      return len;
    }
    blosc2_schunk_free(skeleton);
  }

  uint8_t* cframe;
  bool needs_free;
  int64_t len = blosc2_schunk_to_buffer(schunk, &cframe, &needs_free);
  if (len < 0) {
    return len;
  }
  uint8_t* dest = alloc(len, user_data);
  if (dest == NULL) {
    BLOSC_TRACE_ERROR("Cannot get a buffer for the frame.");
    len = BLOSC2_ERROR_MEMORY_ALLOC;
  }
  else {
    memcpy(dest, cframe, (size_t)len);
  }
  if (needs_free) {
    free(cframe);
  }
  return len;
}


/* Write an in-memory frame out to a file. */
int64_t frame_to_file(blosc2_frame_s* frame, const char* urlpath) {
  blosc2_io_cb *io_cb = blosc2_get_io_cb(frame->schunk->storage->io->id);
  if (io_cb == NULL) {
    BLOSC_TRACE_ERROR("Error getting the input/output API");
    return BLOSC2_ERROR_PLUGIN_IO;
  }
  void* fp = io_cb->open(urlpath, "wb", frame->schunk->storage->io->params);
  if (fp == NULL) {
    BLOSC_TRACE_ERROR("Cannot open %s for writing.", urlpath);
    return BLOSC2_ERROR_FILE_OPEN;
  }
  int64_t io_pos = 0;
  int64_t nitems = io_cb->write(frame->cframe, frame->len, 1, io_pos, fp);
  int close_rc = io_cb->close(fp);
  if (nitems != 1 || close_rc != 0) {
    BLOSC_TRACE_ERROR("Cannot write the frame to %s.", urlpath);
    return BLOSC2_ERROR_FILE_WRITE;
  }
  return nitems * frame->len;
}


/* Append an in-memory frame to a file. */
int64_t append_frame_to_file(blosc2_frame_s* frame, const char* urlpath) {
    blosc2_io_cb *io_cb = blosc2_get_io_cb(frame->schunk->storage->io->id);
    if (io_cb == NULL) {
        BLOSC_TRACE_ERROR("Error getting the input/output API");
        return BLOSC2_ERROR_PLUGIN_IO;
    }
    /* "rb+" rather than "ab": the write below passes an explicit position, and
       POSIX ignores it on an O_APPEND descriptor (every write lands at EOF)
       while Windows honours it.  Without O_APPEND the position means the same
       thing on both.  "rb+" will not create, so create the file first when it
       is not there yet -- which is what "ab" used to cover.  Creating with "ab"
       rather than "wb+": should the "rb+" below have failed for some reason
       other than a missing file, "ab" leaves its contents alone where "wb+"
       would truncate them away.

       Note this gives up O_APPEND's atomic land-at-EOF: two processes appending
       to the same file concurrently can now write at the same offset.  They
       could not use the result before either -- the offset returned here comes
       from a size() that the other process invalidates just the same -- and
       Windows never had the atomicity to begin with, since it honours the
       explicit position even on an append handle. */
    void* fp = io_cb->open(urlpath, "rb+", frame->schunk->storage->io->params);
    if (fp == NULL) {
        fp = io_cb->open(urlpath, "ab", frame->schunk->storage->io->params);
        if (fp != NULL) {
            io_cb->close(fp);
            fp = io_cb->open(urlpath, "rb+", frame->schunk->storage->io->params);
        }
    }
    if (fp == NULL) {
        BLOSC_TRACE_ERROR("Cannot open %s for appending.", urlpath);
        return BLOSC2_ERROR_FILE_OPEN;
    }

    int64_t io_pos = io_cb->size(fp);
    if (io_pos < 0) {
        io_cb->close(fp);
        BLOSC_TRACE_ERROR("Cannot determine the size of %s.", urlpath);
        return BLOSC2_ERROR_FILE_READ;
    }
    int64_t nitems = io_cb->write(frame->cframe, frame->len, 1, io_pos, fp);
    int close_rc = io_cb->close(fp);
    if (nitems != 1 || close_rc != 0) {
        BLOSC_TRACE_ERROR("Cannot append the frame to %s.", urlpath);
        return BLOSC2_ERROR_FILE_WRITE;
    }
    return io_pos;
}


/* Write super-chunk out to a file. */
int64_t blosc2_schunk_to_file(blosc2_schunk* schunk, const char* urlpath) {
  if (urlpath == NULL) {
    BLOSC_TRACE_ERROR("urlpath cannot be NULL");
    return BLOSC2_ERROR_INVALID_PARAM;
  }

  // Accelerated path for in-memory frames
  if (schunk->storage->contiguous && schunk->storage->urlpath == NULL) {
    int64_t len = frame_to_file((blosc2_frame_s*)(schunk->frame), urlpath);
    if (len <= 0) {
      BLOSC_TRACE_ERROR("Error writing to file");
      return len;
    }
    return len;
  }

  // Copy to a contiguous file
  blosc2_storage frame_storage = {.contiguous=true, .urlpath=(char*)urlpath};
  blosc2_schunk* schunk_copy = schunk_copy_as_stored(schunk, &frame_storage);
  if (schunk_copy == NULL) {
    BLOSC_TRACE_ERROR("Error during the conversion of schunk to buffer.");
    return BLOSC2_ERROR_SCHUNK_COPY;
  }
  blosc2_frame_s* frame = (blosc2_frame_s*)(schunk_copy->frame);
  int64_t frame_len = frame->len;
  blosc2_schunk_free(schunk_copy);
  return frame_len;
}


/* Append a super-chunk to a file. */
int64_t blosc2_schunk_append_file(blosc2_schunk* schunk, const char* urlpath) {
    if (urlpath == NULL) {
        BLOSC_TRACE_ERROR("urlpath cannot be NULL");
        return BLOSC2_ERROR_INVALID_PARAM;
    }

    // Accelerated path for in-memory frames
    if (schunk->storage->contiguous && schunk->storage->urlpath == NULL) {
        int64_t offset = append_frame_to_file((blosc2_frame_s*)(schunk->frame), urlpath);
        if (offset <= 0) {
            BLOSC_TRACE_ERROR("Error writing to file");
            return offset;
        }
        return offset;
    }

    // Copy to a contiguous file
    blosc2_storage frame_storage = {.contiguous=true, .urlpath=NULL};
    blosc2_schunk* schunk_copy = schunk_copy_as_stored(schunk, &frame_storage);
    if (schunk_copy == NULL) {
        BLOSC_TRACE_ERROR("Error during the conversion of schunk to buffer.");
        return BLOSC2_ERROR_SCHUNK_COPY;
    }
    blosc2_frame_s* frame = (blosc2_frame_s*)(schunk_copy->frame);
    int64_t offset = append_frame_to_file(frame, urlpath);
    blosc2_schunk_free(schunk_copy);
    return offset;
}


/* Free all memory from a super-chunk. */
void schunk_free_metalayers(blosc2_schunk *schunk) {
  for (int i = 0; i < schunk->nmetalayers; i++) {
    if (schunk->metalayers[i] != NULL) {
      free(schunk->metalayers[i]->name);
      free(schunk->metalayers[i]->content);
      free(schunk->metalayers[i]);
      schunk->metalayers[i] = NULL;
    }
  }
  schunk->nmetalayers = 0;
}


void schunk_free_vlmetalayers(blosc2_schunk *schunk) {
  for (int i = 0; i < schunk->nvlmetalayers; i++) {
    if (schunk->vlmetalayers[i] != NULL) {
      free(schunk->vlmetalayers[i]->name);
      free(schunk->vlmetalayers[i]->content);
      free(schunk->vlmetalayers[i]);
      schunk->vlmetalayers[i] = NULL;
    }
  }
  schunk->nvlmetalayers = 0;
}


int blosc2_schunk_free(blosc2_schunk *schunk) {
  int err = 0;

  // If it is a view, the data belongs to original array and should not be freed
  if (schunk->data != NULL && !schunk->view) {
    for (int i = 0; i < schunk->nchunks; i++) {
      free(schunk->data[i]);
    }
    free(schunk->data);
  }
  if (schunk->cctx != NULL)
    blosc2_free_ctx(schunk->cctx);
  if (schunk->dctx != NULL)
    blosc2_free_ctx(schunk->dctx);
  if (schunk->blockshape != NULL)
    free(schunk->blockshape);

  schunk_free_metalayers(schunk);

  if (schunk->storage != NULL) {
    blosc2_io_cb *io_cb = blosc2_get_io_cb(schunk->storage->io->id);
    if (io_cb != NULL) {
      int rc = io_cb->destroy(schunk->storage->io->params);
      if (rc < 0) {
        BLOSC_TRACE_ERROR("Could not free the I/O resources.");
        err = 1;
      }
    }

    if (schunk->storage->urlpath != NULL) {
      free(schunk->storage->urlpath);
    }
    free(schunk->storage->cparams);
    free(schunk->storage->dparams);
    free(schunk->storage->io);
    free(schunk->storage);
  }

  // If it is a view, the frame belongs to original array and should not be freed
  if (schunk->frame != NULL && !schunk->view) {
    int rc = frame_free((blosc2_frame_s *) schunk->frame);
    if (rc < 0 && err == 0) {
      err = rc;
    }
  }

  schunk_free_vlmetalayers(schunk);

  free(schunk);

  return err;
}


int blosc2_schunk_flush(blosc2_schunk *schunk) {
  BLOSC_ERROR_NULL(schunk, BLOSC2_ERROR_NULL_POINTER);
  if (schunk->view || schunk->frame == NULL) {
    return BLOSC2_ERROR_SUCCESS;
  }
  return frame_flush((blosc2_frame_s *) schunk->frame);
}


/* Create a super-chunk out of a contiguous frame buffer */
blosc2_schunk* blosc2_schunk_from_buffer(uint8_t *cframe, int64_t len, bool copy) {
  // Check that the buffer actually comes from a cframe
  if (cframe == NULL || len < FRAME_HEADER_MINLEN) {
    return NULL;
  }
  char *magic_number = (char *)cframe + FRAME_HEADER_MAGIC;
  if (memcmp(magic_number, "b2frame", sizeof("b2frame")) != 0) {
    return NULL;
  }
  blosc2_frame_s* frame = frame_from_cframe(cframe, len, false);
  if (frame == NULL) {
    return NULL;
  }
  blosc2_schunk* schunk = frame_to_schunk(frame, copy, &BLOSC2_IO_DEFAULTS);
  if (schunk && copy) {
    // Super-chunk has its own copy of frame
    frame_free(frame);
  }
  return schunk;
}


/* Set whether freeing this super-chunk should avoid freeing its contiguous frame buffer */
void blosc2_schunk_avoid_cframe_free(blosc2_schunk *schunk, bool avoid_cframe_free) {
  blosc2_frame_s* frame = (blosc2_frame_s*)schunk->frame;
  if (frame) {
    frame_avoid_cframe_free(frame, avoid_cframe_free);
  }
}


/* Hold the exclusive frame lock across several operations: the operations
   between blosc2_schunk_lock() and blosc2_schunk_unlock() nest on the
   already-held lock (via the frame's lock depth counter) instead of
   re-acquiring it, so the whole bracket is atomic against other handles.
   No-ops (success) when locking is not enabled on the handle. */
int blosc2_schunk_lock(blosc2_schunk *schunk) {
  return frame_lock((blosc2_frame_s*)schunk->frame, true);
}


int blosc2_schunk_unlock(blosc2_schunk *schunk) {
  return frame_unlock((blosc2_frame_s*)schunk->frame);
}


int blosc2_schunk_begin_updates(blosc2_schunk *schunk) {
  BLOSC_ERROR_NULL(schunk, BLOSC2_ERROR_NULL_POINTER);
  return frame_begin_updates((blosc2_frame_s*)schunk->frame);
}


int blosc2_schunk_end_updates(blosc2_schunk *schunk) {
  BLOSC_ERROR_NULL(schunk, BLOSC2_ERROR_NULL_POINTER);
  return frame_end_updates((blosc2_frame_s*)schunk->frame, schunk);
}


/* Re-sync the cached counters (nchunks, nbytes, cbytes) and metalayers of a
   disk-based super-chunk when another handle changed it behind our back.
   A no-op for in-memory super-chunks. */
int blosc2_schunk_refresh(blosc2_schunk *schunk) {
  if (schunk == NULL) {
    return BLOSC2_ERROR_NULL_POINTER;
  }
  if (schunk->frame == NULL) {
    return 0;
  }
  return frame_check_stale((blosc2_frame_s *) schunk->frame);
}


/* Fill an empty frame with special values (fast path). */
int64_t blosc2_schunk_fill_special(blosc2_schunk* schunk, int64_t nitems, int special_value,
                               int32_t chunksize) {
  if (nitems == 0) {
    return 0;
  }

  int32_t typesize = schunk->typesize;
  if (nitems < 0 || chunksize <= 0 || typesize <= 0) {
    BLOSC_TRACE_ERROR("Invalid special fill parameters.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }

  if ((schunk->nbytes > 0) || (schunk->cbytes > 0)) {
    BLOSC_TRACE_ERROR("Filling with special values only works on empty super-chunks");
    return BLOSC2_ERROR_FRAME_SPECIAL;
  }

  // Compute the number of chunks and the length of the offsets chunk
  int32_t chunkitems = chunksize / typesize;
  if (chunkitems <= 0) {
    BLOSC_TRACE_ERROR("chunksize must be >= typesize for special fill.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  int64_t nchunks = nitems / chunkitems;
  if (nchunks > INT_MAX) {
    BLOSC_TRACE_ERROR("nitems is too large.  Try increasing the chunksize.");
    return BLOSC2_ERROR_SCHUNK_SPECIAL;
  }
  if (!blosc2_checked_mul_i64_nonneg(nitems, typesize, NULL)) {
    BLOSC_TRACE_ERROR("nitems is too large for nbytes accounting.");
    return BLOSC2_ERROR_SCHUNK_SPECIAL;
  }
  int32_t leftover_items = (int32_t)(nitems % chunkitems);

  if (schunk->frame == NULL) {
    // Build the special chunks
    int32_t leftover_size = leftover_items * typesize;
    void* chunk = malloc(BLOSC_EXTENDED_HEADER_LENGTH);
    void* chunk2 = malloc(BLOSC_EXTENDED_HEADER_LENGTH);
    blosc2_cparams* cparams;
    blosc2_schunk_get_cparams(schunk, &cparams);
    int csize, csize2;
    switch (special_value) {
      case BLOSC2_SPECIAL_ZERO:
        csize = blosc2_chunk_zeros(*cparams, chunksize, chunk, BLOSC_EXTENDED_HEADER_LENGTH);
        csize2 = blosc2_chunk_zeros(*cparams, leftover_size, chunk2, BLOSC_EXTENDED_HEADER_LENGTH);
        break;
      case BLOSC2_SPECIAL_UNINIT:
        csize = blosc2_chunk_uninit(*cparams, chunksize, chunk, BLOSC_EXTENDED_HEADER_LENGTH);
        csize2 = blosc2_chunk_uninit(*cparams, leftover_size, chunk2, BLOSC_EXTENDED_HEADER_LENGTH);
        break;
      case BLOSC2_SPECIAL_NAN:
        csize = blosc2_chunk_nans(*cparams, chunksize, chunk, BLOSC_EXTENDED_HEADER_LENGTH);
        csize2 = blosc2_chunk_nans(*cparams, leftover_size, chunk2, BLOSC_EXTENDED_HEADER_LENGTH);
        break;
      default:
        BLOSC_TRACE_ERROR("Only zeros, NaNs or non-initialized values are supported.");
        return BLOSC2_ERROR_SCHUNK_SPECIAL;
    }
    free(cparams);
    if (csize < 0 || csize2 < 0) {
      BLOSC_TRACE_ERROR("Error creating special chunks.");
      return BLOSC2_ERROR_SCHUNK_SPECIAL;
    }

    for (int nchunk = 0; nchunk < nchunks; nchunk++) {
      int64_t nchunk_ = blosc2_schunk_append_chunk(schunk, chunk, true);
      if (nchunk_ != nchunk + 1) {
        BLOSC_TRACE_ERROR("Error appending special chunks.");
        return BLOSC2_ERROR_SCHUNK_SPECIAL;
      }
    }

    if (leftover_items) {
      int64_t nchunk_ = blosc2_schunk_append_chunk(schunk, chunk2, true);
      if (nchunk_ != nchunks + 1) {
        BLOSC_TRACE_ERROR("Error appending last special chunk.");
        return BLOSC2_ERROR_SCHUNK_SPECIAL;
      }
    }
    free(chunk);
    free(chunk2);
  }
  else {
    /* Fill an empty frame with special values (fast path). */
    blosc2_frame_s *frame = (blosc2_frame_s *) schunk->frame;
    int64_t total_chunks = nchunks + (leftover_items ? 1 : 0);
    if (!blosc2_nchunks_to_offsets_nbytes(total_chunks, NULL)) {
      BLOSC_TRACE_ERROR("Too many chunks for frame offsets representation.");
      return BLOSC2_ERROR_FRAME_SPECIAL;
    }

    int64_t old_nchunks = schunk->nchunks;
    int64_t old_nbytes = schunk->nbytes;
    int32_t old_chunksize = schunk->chunksize;

    /* Update counters (necessary for the frame_fill_special() logic) */
    if (leftover_items) {
      nchunks += 1;
    }
    schunk->chunksize = chunksize;
    schunk->nchunks = nchunks;
    schunk->nbytes = nitems * typesize;
    int rc = frame_lock(frame, true);
    if (rc < 0) {
      schunk->chunksize = old_chunksize;
      schunk->nchunks = old_nchunks;
      schunk->nbytes = old_nbytes;
      return rc;
    }
    int64_t frame_len = frame_fill_special(frame, nitems, special_value, chunksize, schunk);
    frame_unlock(frame);
    if (frame_len < 0) {
      schunk->chunksize = old_chunksize;
      schunk->nchunks = old_nchunks;
      schunk->nbytes = old_nbytes;
      BLOSC_TRACE_ERROR("Error creating special frame.");
      return frame_len;
    }
  }

  return schunk->nchunks;
}

/* The header of chunk `nchunk` of `schunk` in *chunk: the chunk itself, NULL for a
   missing one, or for a frame a copy in `header` (BLOSC_EXTENDED_HEADER_LENGTH
   bytes), so an on-disk frame does not read the whole chunk.  Returns the cbytes
   of the chunk (0 for a missing one), or a negative value on error. */
static int schunk_get_chunk_header(blosc2_schunk *schunk, int64_t nchunk, uint8_t *header,
                                   const uint8_t **chunk) {
  if (schunk->frame != NULL) {
    *chunk = header;
    return frame_get_chunk_header((blosc2_frame_s *)schunk->frame, nchunk, header);
  }
  *chunk = schunk->data[nchunk];
  if (*chunk == NULL) {
    return 0;
  }
  int32_t chunk_cbytes;
  int rc = blosc2_cbuffer_sizes(*chunk, NULL, &chunk_cbytes, NULL);
  return rc < 0 ? rc : chunk_cbytes;
}

static int schunk_get_chunk_nbytes(blosc2_schunk *schunk, int64_t nchunk, int32_t *chunk_nbytes) {
  uint8_t header[BLOSC_EXTENDED_HEADER_LENGTH];
  const uint8_t *chunk;
  int rc = schunk_get_chunk_header(schunk, nchunk, header, &chunk);
  if (rc < 0) {
    return rc;
  }
  if (chunk == NULL) {
    return BLOSC2_ERROR_DATA;
  }
  return blosc2_cbuffer_sizes(chunk, chunk_nbytes, NULL, NULL);
}

static int schunk_get_chunk_flags2(blosc2_schunk *schunk, int64_t nchunk, uint8_t *chunk_flags2) {
  uint8_t header[BLOSC_EXTENDED_HEADER_LENGTH];
  const uint8_t *chunk;
  int rc = schunk_get_chunk_header(schunk, nchunk, header, &chunk);
  if (rc < 0) {
    return rc;
  }
  if (chunk == NULL) {
    return BLOSC2_ERROR_DATA;
  }
  *chunk_flags2 = get_chunk_flags2(chunk, rc);
  return 0;
}

/* The nbytes and cbytes of chunk `nchunk` that the counters of `schunk` hold:
   none for a missing chunk, no cbytes for a chunk made of its header only. */
static int schunk_get_counted_sizes(blosc2_schunk *schunk, int64_t nchunk, int32_t *chunk_nbytes,
                                    int32_t *chunk_cbytes) {
  *chunk_nbytes = 0;
  *chunk_cbytes = 0;
  uint8_t header[BLOSC_EXTENDED_HEADER_LENGTH];
  const uint8_t *chunk;
  int rc = schunk_get_chunk_header(schunk, nchunk, header, &chunk);
  if (rc < 0 || chunk == NULL) {
    return rc;
  }
  rc = blosc2_cbuffer_sizes(chunk, chunk_nbytes, chunk_cbytes, NULL);
  if (rc < 0) {
    return rc;
  }
  if (*chunk_cbytes == BLOSC2_MAX_OVERHEAD) {
    *chunk_cbytes = 0;
  }
  return BLOSC2_ERROR_SUCCESS;
}


/* How a chunk write hands over its chunk */
typedef enum {
  CHUNK_GIVEN,   // copy=false: the super-chunk owns the chunk after a successful write
  CHUNK_COPIED,  // copy=true: the caller keeps the chunk
  CHUNK_LENT,    // the caller keeps the chunk, which is private memory (see schunk_update_chunk_lent())
} chunk_handover;


/* Whether a write of a chunk handed over as `how` into `frame` (NULL for a plain super-chunk)
   needs a private copy of it.  A plain super-chunk keeps the chunk itself.  A frame stores its
   own copy, but a chunk that the caller keeps may point into storage that the write moves
   (realloc, mremap) or overwrites (the tail that an update shifts): of this frame, or of
   another handle (or process) that maps the same file.  Only a lent chunk is known not to. */
static bool chunk_needs_private_copy(const blosc2_frame_s *frame, chunk_handover how) {
  return how == CHUNK_COPIED || (how == CHUNK_LENT && frame == NULL);
}


/* Free what a write of `chunk` (handed over as `how`, maybe a private copy) into a frame leaves
   to the schunk layer: the frame stores its own copy of the chunk, so a private copy goes in any
   case, and a given chunk once `written`; a failed write leaves any other chunk to the caller. */
static void frame_write_done(uint8_t *chunk, chunk_handover how, bool private_copy, bool written) {
  if (private_copy || (written && how == CHUNK_GIVEN)) {
    free(chunk);
  }
}


/* Append an existing chunk into a super-chunk. */
static int64_t schunk_append_chunk_unlocked(blosc2_schunk *schunk, uint8_t *chunk, chunk_handover how) {
  int32_t chunk_nbytes;
  int32_t chunk_cbytes;
  int64_t nchunks = schunk->nchunks;

  int rc = blosc2_cbuffer_sizes(chunk, &chunk_nbytes, &chunk_cbytes, NULL);
  if (rc < 0) {
    return rc;
  }
  // Saved, so that the super-chunk is left unchanged if appending to the frame fails
  uint8_t old_flags2 = schunk->flags2;
  int32_t old_chunksize = schunk->chunksize;
  int64_t old_current_nchunk = schunk->current_nchunk;
  int64_t old_nbytes = schunk->nbytes;
  int64_t old_cbytes = schunk->cbytes;

  uint8_t flags2 = get_chunk_flags2(chunk, chunk_cbytes);
  bool chunk_vlblocks = (flags2 & BLOSC2_VL_BLOCKS) != 0;
  if (nchunks > 0) {
    uint8_t first_flags2;
    rc = schunk_get_chunk_flags2(schunk, 0, &first_flags2);
    if (rc < 0) {
      return rc;
    }
    if (((first_flags2 & BLOSC2_VL_BLOCKS) != 0) != chunk_vlblocks) {
      BLOSC_TRACE_ERROR("schunks cannot mix regular chunks and VL-block chunks.");
      return BLOSC2_ERROR_CHUNK_APPEND;
    }
  }
  else {
    schunk->flags2 = flags2;
  }

  int32_t last_nbytes = 0;
  if (schunk->chunksize != 0 && nchunks > 0) {
    rc = schunk_get_chunk_nbytes(schunk, nchunks - 1, &last_nbytes);
    if (rc < 0) {
      return rc;
    }
  }
  int32_t chunksize = schunk->chunksize;
  if (!chunksize_after_adding(&schunk->chunksize, nchunks, last_nbytes, chunk_nbytes, true)) {
    BLOSC_TRACE_ERROR("Appending chunks that have different lengths in the same schunk "
                      "is not supported yet: %d > %d.", chunk_nbytes, chunksize);
    return BLOSC2_ERROR_CHUNK_APPEND;
  }

  /* Update counters first: if they would overflow, nothing has been written yet */
  // A frame codes special chunks in their offsets
  int64_t cbytes_chunk = (schunk->frame == NULL || !chunk_special_in_offset(chunk, chunk_cbytes))
                         ? (int64_t) chunk_cbytes : 0;
  int rc_counters = schunk_counters_add_chunk(schunk, chunk_nbytes, cbytes_chunk);
  if (rc_counters < 0) {
    // The checks above may have set the chunk size and flags of the first chunk
    schunk->flags2 = old_flags2;
    schunk->chunksize = old_chunksize;
    return BLOSC2_ERROR_CHUNK_APPEND;
  }
  schunk->current_nchunk = nchunks;
  schunk->nchunks = nchunks + 1;

  blosc2_frame_s* frame = (blosc2_frame_s*)schunk->frame;
  bool private_copy = chunk_needs_private_copy(frame, how);
  if (private_copy) {
    // Make a copy of the chunk
    uint8_t *chunk_copy = malloc(chunk_cbytes);
    if (chunk_copy == NULL) {
      // Nothing has been written yet, so leave the super-chunk as it was
      BLOSC_TRACE_ERROR("Cannot allocate a private copy of the chunk.");
      schunk->flags2 = old_flags2;
      schunk->chunksize = old_chunksize;
      schunk->current_nchunk = old_current_nchunk;
      schunk->nchunks = nchunks;
      schunk->nbytes = old_nbytes;
      schunk->cbytes = old_cbytes;
      return BLOSC2_ERROR_MEMORY_ALLOC;
    }
    memcpy(chunk_copy, chunk, chunk_cbytes);
    chunk = chunk_copy;
  }

  // Update super-chunk or frame
  if (frame == NULL) {
    if (how == CHUNK_GIVEN && (chunk_cbytes < chunk_nbytes)) {
      // We still want to do a shrink of the chunk
      chunk = realloc(chunk, chunk_cbytes);
    }

    /* Make space for appending the copy of the chunk and do it */
    if ((nchunks + 1) * sizeof(void *) > schunk->data_len) {
      // Extend the data pointer by one memory page (4k)
      schunk->data_len += 4096;  // must be a multiple of sizeof(void*)
      schunk->data = realloc(schunk->data, schunk->data_len);
    }
    schunk->data[nchunks] = chunk;
  }
  else {
    bool written = frame_append_chunk(frame, chunk, schunk) != NULL;
    frame_write_done(chunk, how, private_copy, written);
    if (!written) {
      BLOSC_TRACE_ERROR("Problems appending a chunk.");
      schunk->flags2 = old_flags2;
      schunk->chunksize = old_chunksize;
      schunk->current_nchunk = old_current_nchunk;
      schunk->nchunks = nchunks;
      schunk->nbytes = old_nbytes;
      schunk->cbytes = old_cbytes;
      return BLOSC2_ERROR_CHUNK_APPEND;
    }
  }
  return schunk->nchunks;
}


static int64_t schunk_append_chunk_locked(blosc2_schunk *schunk, uint8_t *chunk, chunk_handover how) {
  blosc2_frame_s* frame = (blosc2_frame_s*)schunk->frame;
  int rc = frame_lock(frame, true);
  if (rc < 0) {
    return rc;
  }
  // Sync the cached counters before the delta below is applied to them, so a
  // handle whose lock acquisition just flagged staleness does not persist
  // wrong nbytes/cbytes/nchunks (see plans/todo-locking-swmr.md item 1).
  rc = frame_check_stale(frame);
  if (rc < 0) {
    frame_unlock(frame);
    return rc;
  }
  int64_t nchunks = schunk_append_chunk_unlocked(schunk, chunk, how);
  frame_unlock(frame);
  return nchunks;
}


/* Append an existing @p chunk to a super-chunk. */
int64_t blosc2_schunk_append_chunk(blosc2_schunk *schunk, uint8_t *chunk, bool copy) {
  return schunk_append_chunk_locked(schunk, chunk, copy ? CHUNK_COPIED : CHUNK_GIVEN);
}


/* Insert an existing @p chunk in a specified position on a super-chunk */
static int64_t schunk_insert_chunk_unlocked(blosc2_schunk *schunk, int64_t nchunk, uint8_t *chunk,
                                            chunk_handover how) {
  int rc = validate_nchunk(schunk, nchunk, true, "blosc2_schunk_insert_chunk");
  if (rc < 0) {
    return rc;
  }

  int32_t chunk_nbytes;
  int32_t chunk_cbytes;
  int64_t nchunks = schunk->nchunks;

  rc = blosc2_cbuffer_sizes(chunk, &chunk_nbytes, &chunk_cbytes, NULL);
  if (rc < 0) {
    return rc;
  }
  // Saved, so that the super-chunk is left unchanged if inserting into the frame fails
  uint8_t old_flags2 = schunk->flags2;
  int32_t old_chunksize = schunk->chunksize;
  int64_t old_current_nchunk = schunk->current_nchunk;
  int64_t old_nbytes = schunk->nbytes;
  int64_t old_cbytes = schunk->cbytes;
  uint8_t flags2 = get_chunk_flags2(chunk, chunk_cbytes);
  bool chunk_vlblocks = (flags2 & BLOSC2_VL_BLOCKS) != 0;
  if (nchunks > 0) {
    uint8_t first_flags2;
    rc = schunk_get_chunk_flags2(schunk, 0, &first_flags2);
    if (rc < 0) {
      return rc;
    }
    if (((first_flags2 & BLOSC2_VL_BLOCKS) != 0) != chunk_vlblocks) {
      BLOSC_TRACE_ERROR("schunks cannot mix regular chunks and VL-block chunks.");
      return BLOSC2_ERROR_CHUNK_INSERT;
    }
  }
  else {
    schunk->flags2 = flags2;
  }

  int32_t last_nbytes = 0;
  if (schunk->chunksize != 0 && nchunks > 0) {
    rc = schunk_get_chunk_nbytes(schunk, nchunks - 1, &last_nbytes);
    if (rc < 0) {
      return rc;
    }
  }
  int32_t chunksize = schunk->chunksize;
  if (!chunksize_after_adding(&schunk->chunksize, nchunks, last_nbytes, chunk_nbytes,
                              nchunk == nchunks)) {
    BLOSC_TRACE_ERROR("Inserting chunks that have different lengths in the same schunk "
                      "is not supported yet: %d > %d.", chunk_nbytes, chunksize);
    return BLOSC2_ERROR_CHUNK_INSERT;
  }

  /* Update counters first: if they would overflow, nothing has been written yet */
  // A frame codes special chunks in their offsets
  int64_t cbytes_chunk = (schunk->frame == NULL || !chunk_special_in_offset(chunk, chunk_cbytes))
                         ? (int64_t) chunk_cbytes : 0;
  int rc_counters = schunk_counters_add_chunk(schunk, chunk_nbytes, cbytes_chunk);
  if (rc_counters < 0) {
    // The checks above may have set the chunk size and flags of the first chunk
    schunk->flags2 = old_flags2;
    schunk->chunksize = old_chunksize;
    return BLOSC2_ERROR_CHUNK_INSERT;
  }
  schunk->current_nchunk = nchunk;
  schunk->nchunks = nchunks + 1;

  blosc2_frame_s* frame = (blosc2_frame_s*)schunk->frame;
  bool private_copy = chunk_needs_private_copy(frame, how);
  if (private_copy) {
    // Make a copy of the chunk
    uint8_t *chunk_copy = malloc(chunk_cbytes);
    if (chunk_copy == NULL) {
      // Nothing has been written yet, so leave the super-chunk as it was
      BLOSC_TRACE_ERROR("Cannot allocate a private copy of the chunk.");
      schunk->flags2 = old_flags2;
      schunk->chunksize = old_chunksize;
      schunk->current_nchunk = old_current_nchunk;
      schunk->nchunks = nchunks;
      schunk->nbytes = old_nbytes;
      schunk->cbytes = old_cbytes;
      return BLOSC2_ERROR_MEMORY_ALLOC;
    }
    memcpy(chunk_copy, chunk, chunk_cbytes);
    chunk = chunk_copy;
  }

  // Update super-chunk or frame
  if (frame == NULL) {
    if (how == CHUNK_GIVEN && (chunk_cbytes < chunk_nbytes)) {
      // We still want to do a shrink of the chunk
      chunk = realloc(chunk, chunk_cbytes);
    }

    // Make space for appending the copy of the chunk and do it
    if ((nchunks + 1) * sizeof(void *) > schunk->data_len) {
      // Extend the data pointer by one memory page (4k)
      schunk->data_len += 4096;  // must be a multiple of sizeof(void*)
      schunk->data = realloc(schunk->data, schunk->data_len);
    }

    // Reorder the offsets and insert the new chunk
    for (int64_t i = nchunks; i > nchunk; --i) {
      schunk->data[i] = schunk->data[i-1];
    }
    schunk->data[nchunk] = chunk;
  }

  else {
    bool written = frame_insert_chunk(frame, nchunk, chunk, schunk) != NULL;
    frame_write_done(chunk, how, private_copy, written);
    if (!written) {
      BLOSC_TRACE_ERROR("Problems inserting a chunk in a frame.");
      schunk->flags2 = old_flags2;
      schunk->chunksize = old_chunksize;
      schunk->current_nchunk = old_current_nchunk;
      schunk->nchunks = nchunks;
      schunk->nbytes = old_nbytes;
      schunk->cbytes = old_cbytes;
      return BLOSC2_ERROR_CHUNK_INSERT;
    }
  }
  return schunk->nchunks;
}


static int64_t schunk_insert_chunk_locked(blosc2_schunk *schunk, int64_t nchunk, uint8_t *chunk,
                                          chunk_handover how) {
  blosc2_frame_s* frame = (blosc2_frame_s*)schunk->frame;
  int rc = frame_lock(frame, true);
  if (rc < 0) {
    return rc;
  }
  // See schunk_append_chunk_locked() for why this must happen before the
  // counter deltas below are applied.
  rc = frame_check_stale(frame);
  if (rc < 0) {
    frame_unlock(frame);
    return rc;
  }
  int64_t nchunks = schunk_insert_chunk_unlocked(schunk, nchunk, chunk, how);
  frame_unlock(frame);
  return nchunks;
}


/* Insert an existing @p chunk in a specified position on a super-chunk. */
int64_t blosc2_schunk_insert_chunk(blosc2_schunk *schunk, int64_t nchunk, uint8_t *chunk, bool copy) {
  return schunk_insert_chunk_locked(schunk, nchunk, chunk, copy ? CHUNK_COPIED : CHUNK_GIVEN);
}


static int64_t schunk_update_chunk_unlocked(blosc2_schunk *schunk, int64_t nchunk, uint8_t *chunk,
                                            chunk_handover how) {
  int rc = validate_nchunk(schunk, nchunk, false, "blosc2_schunk_update_chunk");
  if (rc < 0) {
    return rc;
  }

  uint8_t old_flags2 = schunk->flags2;
  int32_t old_chunksize = schunk->chunksize;
  int64_t old_current_nchunk = schunk->current_nchunk;
  int64_t old_nbytes = schunk->nbytes;
  int64_t old_cbytes = schunk->cbytes;

  int32_t chunk_nbytes;
  int32_t chunk_cbytes;

  rc = blosc2_cbuffer_sizes(chunk, &chunk_nbytes, &chunk_cbytes, NULL);
  if (rc < 0) {
    return rc;
  }
  uint8_t flags2 = get_chunk_flags2(chunk, chunk_cbytes);
  bool chunk_vlblocks = (flags2 & BLOSC2_VL_BLOCKS) != 0;
  if (schunk->nchunks > 1 || (schunk->nchunks == 1 && nchunk != 0)) {
    int64_t ref_nchunk = (nchunk == 0) ? 1 : 0;
    uint8_t ref_flags2;
    rc = schunk_get_chunk_flags2(schunk, ref_nchunk, &ref_flags2);
    if (rc < 0) {
      return rc;
    }
    if (((ref_flags2 & BLOSC2_VL_BLOCKS) != 0) != chunk_vlblocks) {
      BLOSC_TRACE_ERROR("schunks cannot mix regular chunks and VL-block chunks.");
      return BLOSC2_ERROR_CHUNK_UPDATE;
    }
  }
  else {
    schunk->flags2 = flags2;
  }

  int32_t chunksize = schunk->chunksize;
  bool variable_chunksize = (chunksize == 0);
  if (chunksize == -1) {
    schunk->chunksize = chunk_nbytes;  // The super-chunk is initialized now
    chunksize = schunk->chunksize;
  }

  if (!variable_chunksize && (chunk_nbytes > chunksize ||
      (nchunk != schunk->nchunks - 1 && chunk_nbytes != chunksize))) {
    variable_chunksize = true;
    schunk->chunksize = 0;
  }
  if (!variable_chunksize && chunksize > 0 && chunk_nbytes > chunksize) {
    BLOSC_TRACE_ERROR("Updating chunks having different lengths in the same schunk "
                      "is not supported yet: %d > %d.", chunk_nbytes, chunksize);
    return BLOSC2_ERROR_CHUNK_UPDATE;
  }

  // Only the sizes of the old chunk are needed, so do not read all of it from disk
  int32_t chunk_nbytes_old;
  int32_t chunk_cbytes_old;
  rc = schunk_get_counted_sizes(schunk, nchunk, &chunk_nbytes_old, &chunk_cbytes_old);
  if (rc < 0) {
    BLOSC_TRACE_ERROR("%" PRId64 " chunk can not be obtained from schunk.", nchunk);
    return rc;
  }
  schunk->current_nchunk = nchunk;

  blosc2_frame_s* frame = (blosc2_frame_s*)(schunk->frame);
  bool private_copy = chunk_needs_private_copy(frame, how);
  if (private_copy) {
    // Make a copy of the chunk
    uint8_t *chunk_copy = malloc(chunk_cbytes);
    if (chunk_copy == NULL) {
      // The counters are updated below, so only what the checks above changed is restored
      BLOSC_TRACE_ERROR("Cannot allocate a private copy of the chunk.");
      schunk->flags2 = old_flags2;
      schunk->chunksize = old_chunksize;
      schunk->current_nchunk = old_current_nchunk;
      return BLOSC2_ERROR_MEMORY_ALLOC;
    }
    memcpy(chunk_copy, chunk, chunk_cbytes);
    chunk = chunk_copy;
  }

  // A frame codes special chunks in their offsets
  int64_t cbytes_chunk = (frame == NULL || !chunk_special_in_offset(chunk, chunk_cbytes))
                         ? (int64_t) chunk_cbytes : 0;
  int rc_counters = schunk_counters_replace_chunk(schunk, chunk_nbytes_old, chunk_cbytes_old,
                                                  chunk_nbytes, cbytes_chunk);
  if (rc_counters < 0) {
    if (private_copy) {
      free(chunk);
    }
    schunk->flags2 = old_flags2;
    schunk->chunksize = old_chunksize;
    schunk->current_nchunk = old_current_nchunk;
    return BLOSC2_ERROR_CHUNK_UPDATE;
  }

  // Update super-chunk or frame
  if (schunk->frame == NULL) {
    if (how == CHUNK_GIVEN && (chunk_cbytes < chunk_nbytes)) {
      // We still want to do a shrink of the chunk
      chunk = realloc(chunk, chunk_cbytes);
    }

    // Free old chunk and add reference to new chunk
    if (schunk->data[nchunk] != 0) {
      free(schunk->data[nchunk]);
    }
    schunk->data[nchunk] = chunk;
  }
  else {
    bool written = frame_update_chunk(frame, nchunk, chunk, schunk, chunk_cbytes_old) != NULL;
    frame_write_done(chunk, how, private_copy, written);
    if (!written) {
      BLOSC_TRACE_ERROR("Problems updating a chunk in a frame.");
      schunk->flags2 = old_flags2;
      schunk->chunksize = old_chunksize;
      schunk->current_nchunk = old_current_nchunk;
      schunk->nbytes = old_nbytes;
      schunk->cbytes = old_cbytes;
      return BLOSC2_ERROR_CHUNK_UPDATE;
    }
  }

  return schunk->nchunks;
}

static int64_t schunk_update_chunk_locked(blosc2_schunk *schunk, int64_t nchunk, uint8_t *chunk,
                                          chunk_handover how) {
  blosc2_frame_s* frame = (blosc2_frame_s*)schunk->frame;
  int rc = frame_lock(frame, true);
  if (rc < 0) {
    return rc;
  }
  int64_t nchunks = schunk_update_chunk_unlocked(schunk, nchunk, chunk, how);
  frame_unlock(frame);
  return nchunks;
}

/* Update the chunk at a specified position of a super-chunk. */
int64_t blosc2_schunk_update_chunk(blosc2_schunk *schunk, int64_t nchunk, uint8_t *chunk, bool copy) {
  return schunk_update_chunk_locked(schunk, nchunk, chunk, copy ? CHUNK_COPIED : CHUNK_GIVEN);
}

/* See blosc-private.h */
int64_t schunk_update_chunk_lent(blosc2_schunk *schunk, int64_t nchunk, uint8_t *chunk) {
  return schunk_update_chunk_locked(schunk, nchunk, chunk, CHUNK_LENT);
}


static int64_t schunk_delete_chunk_unlocked(blosc2_schunk *schunk, int64_t nchunk) {
  int rc = validate_nchunk(schunk, nchunk, false, "blosc2_schunk_delete_chunk");
  if (rc < 0) {
    return rc;
  }

  // Only the sizes of the old chunk are needed (see schunk_update_chunk_unlocked)
  int32_t chunk_nbytes_old;
  int32_t chunk_cbytes_old;
  rc = schunk_get_counted_sizes(schunk, nchunk, &chunk_nbytes_old, &chunk_cbytes_old);
  if (rc < 0) {
    BLOSC_TRACE_ERROR("%" PRId64 "chunk can not be obtained from schunk.", nchunk);
    return rc;
  }
  blosc2_frame_s* frame = (blosc2_frame_s*)(schunk->frame);
  int64_t cbytes_sub = (frame == NULL || frame->sframe) ? (int64_t) chunk_cbytes_old : 0;
  int rc_counters = schunk_counters_replace_chunk(schunk, chunk_nbytes_old, cbytes_sub, 0, 0);
  if (rc_counters < 0) {
    return BLOSC2_ERROR_CHUNK_UPDATE;
  }
  schunk->current_nchunk = nchunk;
  schunk->nchunks -= 1;
  if (schunk->nchunks == 0) {
    schunk->flags2 = 0;
  }

  // Update super-chunk or frame
  if (schunk->frame == NULL) {
    // Free old chunk
    if (schunk->data[nchunk] != 0) {
      free(schunk->data[nchunk]);
    }
    // Reorder the offsets and insert the new chunk
    for (int64_t i = nchunk; i < schunk->nchunks; i++) {
      schunk->data[i] = schunk->data[i + 1];
    }
    schunk->data[schunk->nchunks] = NULL;

  }
  else {
    if (frame_delete_chunk(frame, nchunk, schunk) == NULL) {
      BLOSC_TRACE_ERROR("Problems deleting a chunk in a frame.");
      return BLOSC2_ERROR_CHUNK_UPDATE;
    }
  }
  return schunk->nchunks;
}


/* Delete the chunk at a specified position of a super-chunk. */
int64_t blosc2_schunk_delete_chunk(blosc2_schunk *schunk, int64_t nchunk) {
  BLOSC_ERROR_NULL(schunk, BLOSC2_ERROR_NULL_POINTER);
  blosc2_frame_s* frame = (blosc2_frame_s*)schunk->frame;
  int rc = frame_lock(frame, true);
  if (rc < 0) {
    return rc;
  }
  int64_t nchunks = schunk_delete_chunk_unlocked(schunk, nchunk);
  frame_unlock(frame);
  return nchunks;
}


/* See blosc-private.h */
uint8_t *schunk_scratch_malloc(const blosc2_schunk *schunk, int32_t nbytes, size_t *capacity) {
  if (schunk->frame != NULL) {
    return blosc2_tmp_malloc((size_t) nbytes, capacity);
  }
  *capacity = 0;
  return malloc((size_t) nbytes);
}


typedef enum {
  WRITE_APPEND,
  WRITE_INSERT,
  WRITE_UPDATE,
} chunk_write_op;


/* Compress @p src (@p nbytes) with the super-chunk's context and append, insert or update the
   chunk at @p nchunk (ignored for appends).  Always compresses into a reusable thread-local
   scratch buffer (see blosc2_tmp_malloc()) so repeated chunks avoid allocating and faulting
   fresh multi-megabyte VM pages.  A frame stores its own copy; compressible plain chunks
   (cbytes < nbytes / 2) are lent so the schunk allocates an exact cbytes buffer directly instead
   of shrinking a multi-megabyte buffer via realloc(). */
static int64_t schunk_compress_store(blosc2_schunk *schunk, int64_t nchunk, const void *src,
                                     int32_t nbytes, chunk_write_op op, const char *func_name) {
  if (nbytes < 0 || nbytes > BLOSC2_MAX_BUFFERSIZE) {
    BLOSC_TRACE_ERROR("nbytes ('%d') is out of range [0, %d] in %s.", nbytes,
                      BLOSC2_MAX_BUFFERSIZE, func_name);
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  // `nchunk` is left to the store below, which checks it under the frame lock (inserts and
  // appends after refreshing a handle that another one made stale).
  bool in_frame = schunk->frame != NULL;
  int32_t dest_nbytes = nbytes + BLOSC2_MAX_OVERHEAD;
  size_t capacity;
  uint8_t *chunk = blosc2_tmp_malloc((size_t)dest_nbytes, &capacity);
  BLOSC_ERROR_NULL(chunk, BLOSC2_ERROR_MEMORY_ALLOC);
  // Prefilters read the number of the chunk being compressed
  int64_t old_current_nchunk = schunk->current_nchunk;
  schunk->current_nchunk = nchunk;
  int cbytes = blosc2_compress_ctx(schunk->cctx, src, nbytes, chunk, dest_nbytes);
  if (cbytes <= 0) {
    blosc2_tmp_free(chunk, capacity);
    schunk->current_nchunk = old_current_nchunk;
    BLOSC_TRACE_ERROR("Cannot compress the buffer in %s.", func_name);
    return cbytes < 0 ? cbytes : BLOSC2_ERROR_WRITE_BUFFER;
  }
  bool lend = in_frame || (cbytes < nbytes / 2);
  chunk_handover how = lend ? CHUNK_LENT : CHUNK_GIVEN;
  int64_t nchunks;
  switch (op) {
    case WRITE_APPEND:
      nchunks = schunk_append_chunk_locked(schunk, chunk, how);
      break;
    case WRITE_INSERT:
      nchunks = schunk_insert_chunk_locked(schunk, nchunk, chunk, how);
      break;
    default:
      nchunks = schunk_update_chunk_locked(schunk, nchunk, chunk, how);
      break;
  }
  // A lent buffer stays in the thread-local cache; a failed store leaves it to us
  if (lend || nchunks < 0) {
    blosc2_tmp_free(chunk, capacity);
  }
  if (nchunks < 0) {
    schunk->current_nchunk = old_current_nchunk;
    BLOSC_TRACE_ERROR("Cannot store the compressed buffer in %s.", func_name);
  }
  return nchunks;
}


/* Append a data buffer to a super-chunk. */
int64_t blosc2_schunk_append_buffer(blosc2_schunk *schunk, const void *src, int32_t nbytes) {
  return schunk_compress_store(schunk, schunk->nchunks, src, nbytes, WRITE_APPEND,
                               "blosc2_schunk_append_buffer");
}


/* Insert a data buffer as a new chunk in a specified position of a super-chunk. */
int64_t blosc2_schunk_insert_buffer(blosc2_schunk *schunk, int64_t nchunk, const void *src,
                                    int32_t nbytes) {
  return schunk_compress_store(schunk, nchunk, src, nbytes, WRITE_INSERT,
                               "blosc2_schunk_insert_buffer");
}


/* Replace the chunk at a specified position of a super-chunk with a data buffer. */
int64_t blosc2_schunk_update_buffer(blosc2_schunk *schunk, int64_t nchunk, const void *src,
                                    int32_t nbytes) {
  return schunk_compress_store(schunk, nchunk, src, nbytes, WRITE_UPDATE,
                               "blosc2_schunk_update_buffer");
}


/* Decompress and return a chunk that is part of a super-chunk. */
int blosc2_schunk_decompress_chunk(blosc2_schunk *schunk, int64_t nchunk,
                                   void *dest, int32_t nbytes) {
  int rc = validate_nchunk(schunk, nchunk, false, "blosc2_schunk_decompress_chunk");
  if (rc < 0) {
    return rc;
  }

  int32_t chunk_nbytes;
  int32_t chunk_cbytes;
  int chunksize;
  blosc2_frame_s* frame = (blosc2_frame_s*)schunk->frame;

  schunk->current_nchunk = nchunk;
  if (frame == NULL) {
    uint8_t* src = schunk->data[nchunk];
    if (src == 0) {
      return 0;
    }

    rc = blosc2_cbuffer_sizes(src, &chunk_nbytes, &chunk_cbytes, NULL);
    if (rc < 0) {
      return rc;
    }

    if (nbytes < chunk_nbytes) {
      BLOSC_TRACE_ERROR("Buffer size is too small for the decompressed buffer "
                        "('%d' bytes, but '%d' are needed).", nbytes, chunk_nbytes);
      return BLOSC2_ERROR_INVALID_PARAM;
    }

    chunksize = blosc2_decompress_ctx(schunk->dctx, src, chunk_cbytes, dest, nbytes);
    if (chunksize < 0 || chunksize != chunk_nbytes) {
      BLOSC_TRACE_ERROR("Error in decompressing chunk.");
      if (chunksize < 0)
        return chunksize;
      return BLOSC2_ERROR_FAILURE;
    }
  } else {
    rc = frame_lock(frame, false);
    if (rc < 0) {
      return rc;
    }
    chunksize = frame_decompress_chunk(schunk->dctx, frame, nchunk, dest, nbytes);
    frame_unlock(frame);
    if (chunksize < 0) {
      return chunksize;
    }
  }
  return chunksize;
}


/* Return a compressed chunk that is part of a super-chunk in the `chunk` parameter.
 * If the super-chunk is backed by a frame that is disk-based, a buffer is allocated for the
 * (compressed) chunk, and hence a free is needed.  You can check if the chunk requires a free
 * with the `needs_free` parameter.
 * If the chunk does not need a free, it means that a pointer to the location in the super-chunk
 * (or the backing in-memory frame) is returned in the `chunk` parameter.
 *
 * The size of the (compressed) chunk is returned.  If some problem is detected, a negative code
 * is returned instead.
*/
int blosc2_schunk_get_chunk(blosc2_schunk *schunk, int64_t nchunk, uint8_t **chunk, bool *needs_free) {
  int rc = validate_nchunk(schunk, nchunk, false, "blosc2_schunk_get_chunk");
  if (rc < 0) {
    return rc;
  }

  if (ctx_uses_parallel_backend(schunk->dctx)) {
    blosc2_pthread_mutex_lock(&schunk->dctx->nchunk_mutex);
    schunk->current_nchunk = nchunk;
    blosc2_pthread_mutex_unlock(&schunk->dctx->nchunk_mutex);
  }
  else {
    schunk->current_nchunk = nchunk;
  }
  blosc2_frame_s* frame = (blosc2_frame_s*)schunk->frame;
  if (frame != NULL) {
    rc = frame_lock(frame, false);
    if (rc < 0) {
      return rc;
    }
    rc = frame_get_chunk(frame, nchunk, chunk, needs_free);
    frame_unlock(frame);
    return rc;
  }

  *chunk = schunk->data[nchunk];
  if (*chunk == 0) {
    *needs_free = 0;
    return 0;
  }

  *needs_free = false;
  int32_t chunk_cbytes;
  rc = blosc2_cbuffer_sizes(*chunk, NULL, &chunk_cbytes, NULL);
  if (rc < 0) {
    return rc;
  }
  return (int)chunk_cbytes;
}


/* See blosc2.h */
int blosc2_schunk_get_chunk_range(blosc2_schunk *schunk, int64_t nchunk, int64_t *offset, int64_t *nbytes) {
  BLOSC_ERROR_NULL(schunk, BLOSC2_ERROR_NULL_POINTER);
  BLOSC_ERROR_NULL(offset, BLOSC2_ERROR_NULL_POINTER);
  BLOSC_ERROR_NULL(nbytes, BLOSC2_ERROR_NULL_POINTER);
  blosc2_frame_s* frame = (blosc2_frame_s*)schunk->frame;
  if (frame == NULL) {
    BLOSC_TRACE_ERROR("The super-chunk is not stored in a frame.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  int rc = frame_lock(frame, false);
  if (rc < 0) {
    return rc;
  }
  int64_t range[2];
  rc = frame_get_chunk_ranges(frame, &nchunk, 1, range);
  frame_unlock(frame);
  if (rc >= 0) {
    *offset = range[0];
    *nbytes = range[1];
  }
  return rc;
}


/* Return a compressed chunk that is part of a super-chunk in the `chunk` parameter.
 * If the super-chunk is backed by a frame that is disk-based, a buffer is allocated for the
 * (compressed) chunk, and hence a free is needed.  You can check if the chunk requires a free
 * with the `needs_free` parameter.
 * If the chunk does not need a free, it means that a pointer to the location in the super-chunk
 * (or the backing in-memory frame) is returned in the `chunk` parameter.
 *
 * The size of the (compressed) chunk is returned.  If some problem is detected, a negative code
 * is returned instead.
*/
int blosc2_schunk_get_lazychunk(blosc2_schunk *schunk, int64_t nchunk, uint8_t **chunk, bool *needs_free) {
  int rc = validate_nchunk(schunk, nchunk, false, "blosc2_schunk_get_lazychunk");
  if (rc < 0) {
    return rc;
  }

  if (ctx_uses_parallel_backend(schunk->dctx)) {
    blosc2_pthread_mutex_lock(&schunk->dctx->nchunk_mutex);
    schunk->current_nchunk = nchunk;
    blosc2_pthread_mutex_unlock(&schunk->dctx->nchunk_mutex);
  }
  else {
    schunk->current_nchunk = nchunk;
  }
  blosc2_frame_s* frame = (blosc2_frame_s*)schunk->frame;
  if (schunk->frame != NULL) {
    rc = frame_lock(frame, false);
    if (rc < 0) {
      return rc;
    }
    rc = frame_get_lazychunk(frame, nchunk, chunk, needs_free);
    frame_unlock(frame);
    return rc;
  }

  *chunk = schunk->data[nchunk];
  if (*chunk == 0) {
    *needs_free = 0;
    return 0;
  }

  *needs_free = false;
  int32_t chunk_cbytes;
  rc = blosc2_cbuffer_sizes(*chunk, NULL, &chunk_cbytes, NULL);
  if (rc < 0) {
    return rc;
  }
  return (int)chunk_cbytes;
}


int blosc2_schunk_get_vlblock(blosc2_schunk *schunk, int64_t nchunk, int32_t nblock,
                              uint8_t **dest, int32_t *destsize) {
  if (schunk == NULL || dest == NULL || destsize == NULL) {
    BLOSC_TRACE_ERROR("schunk, dest, and destsize must not be NULL.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }

  uint8_t *chunk = NULL;
  bool needs_free = false;
  int cbytes = blosc2_schunk_get_chunk(schunk, nchunk, &chunk, &needs_free);
  if (cbytes < 0) {
    return cbytes;
  }
  if (chunk == NULL || cbytes == 0) {
    BLOSC_TRACE_ERROR("Chunk %" PRId64 " is not initialized.", nchunk);
    return BLOSC2_ERROR_INVALID_PARAM;
  }

  int result = blosc2_vldecompress_block_ctx(schunk->dctx, chunk, cbytes,
                                             nblock, dest, destsize);
  if (needs_free) {
    free(chunk);
  }
  return result;
}

/* Whether a read of `nbytes` bytes at `chunk_start` that is not the whole chunk should decompress
   the blocks it needs in parallel (see masked_slice_read()) instead of one after the other with
   getitem. */
static bool use_masked_slice_read(blosc2_schunk *schunk, const uint8_t *chunk, int32_t cbytes,
                                  int32_t blocksize, int32_t chunk_start, int32_t nbytes) {
  blosc2_context *dctx = schunk->dctx;
  if (dctx->new_nthreads <= 1 || dctx->postfilter != NULL || blocksize <= 0 ||
      cbytes < BLOSC_EXTENDED_HEADER_LENGTH) {
    return false;
  }
  uint8_t flags = chunk[BLOSC2_CHUNK_FLAGS];
  uint8_t blosc2_flags = chunk[BLOSC2_CHUNK_BLOSC2_FLAGS];
  bool extended_header = (flags & BLOSC_DOSHUFFLE) && (flags & BLOSC_DOBITSHUFFLE);
  // Memcpyed and special-value chunks cost getitem nothing to decode, VL-block ones do not support
  // it, and the postfilter that does the copy is bypassed by instrumented codecs
  if (!extended_header || (flags & BLOSC_MEMCPYED) || ((blosc2_flags >> 4) & BLOSC2_SPECIAL_MASK) != 0 ||
      (blosc2_flags & BLOSC2_INSTR_CODEC) || (get_chunk_flags2(chunk, cbytes) & BLOSC2_VL_BLOCKS)) {
    return false;
  }
  // DELTA decodes against the first block of the destination, which the postfilter never writes
  if (filters_contain(chunk + BLOSC2_CHUNK_FILTER_CODES, BLOSC_DELTA)) {
    return false;
  }
  // Let getitem report a range that the chunk does not hold
  if ((int64_t) chunk_start + nbytes > sw32_(chunk + BLOSC2_CHUNK_NBYTES)) {
    return false;
  }
  int32_t nblocks_needed = (chunk_start + nbytes - 1) / blocksize - chunk_start / blocksize + 1;
  // Below this, waking the threads costs more than decoding serially (LZ4, 256 KB blocks: 2 blocks
  // took 1.5x longer in parallel, 8 blocks 2.4x shorter)
  return nblocks_needed >= 4 && nbytes >= 1024 * 1024;
}


typedef struct {
  uint8_t *dest;
  int32_t start;
  int32_t stop;
} range_scatter;


// Copy the part of a decompressed block that falls into the slice, in the thread that decoded it
static int range_scatter_postfilter(blosc2_postfilter_params *params) {
  const range_scatter *scatter = params->user_data;
  int32_t lo = params->offset > scatter->start ? params->offset : scatter->start;
  int32_t hi = params->offset + params->size < scatter->stop ? params->offset + params->size : scatter->stop;
  if (lo < hi) {
    memcpy(scatter->dest + (lo - scatter->start), params->input + (lo - params->offset), hi - lo);
  }
  return 0;
}


/* See blosc-private.h */
int schunk_decompress_masked(blosc2_schunk *schunk, int64_t nchunk, const uint8_t *chunk, int32_t cbytes,
                             const bool *maskout, int32_t nblocks, blosc2_postfilter_fn postfilter,
                             void *user_data, void *dest, int32_t destsize) {
  blosc2_context *dctx = schunk->dctx;
  int rc = blosc2_set_maskout(dctx, (bool *) maskout, nblocks);
  if (rc < 0) {
    return rc;
  }
  blosc2_postfilter_fn saved_postfilter = dctx->postfilter;
  blosc2_postfilter_params *saved_postparams = dctx->postparams;
  blosc2_postfilter_params params;
  if (postfilter != NULL) {
    memset(&params, 0, sizeof(params));
    params.user_data = user_data;
    dctx->postfilter = postfilter;
    dctx->postparams = &params;
  }
  if (chunk != NULL) {
    rc = blosc2_decompress_ctx(dctx, chunk, cbytes, dest, destsize);
  }
  else {
    rc = blosc2_schunk_decompress_chunk(schunk, nchunk, dest, destsize);
  }
  dctx->postfilter = saved_postfilter;
  dctx->postparams = saved_postparams;
  // A decompression that failed early, or a missing chunk, leaves the mask set
  ctx_clear_maskout(dctx);
  return rc;
}


/* Read `nbytes` bytes at `chunk_start` of `chunk` into `dest`: the threads of the decompression
   context decode only the blocks that hold them, and copy each one straight to `dest`. */
static int masked_slice_read(blosc2_schunk *schunk, uint8_t *chunk, int32_t cbytes, int32_t blocksize,
                             int32_t chunk_start, int32_t nbytes, uint8_t *dest) {
  int32_t chunk_nbytes = sw32_(chunk + BLOSC2_CHUNK_NBYTES);
  if (chunk_nbytes <= 0 || blocksize <= 0) {
    // Both sizes come from the chunk header and drive two allocations below
    BLOSC_TRACE_ERROR("Corrupted chunk sizes (nbytes=%d, blocksize=%d).", chunk_nbytes, blocksize);
    return BLOSC2_ERROR_DATA;
  }
  int32_t nblocks = chunk_nbytes / blocksize + (chunk_nbytes % blocksize != 0);
  int32_t nblock_start = chunk_start / blocksize;
  int32_t nblock_stop = (chunk_start + nbytes - 1) / blocksize;
  // The decompressor wants a chunk-sized destination, but with a postfilter it never writes to it
  uint8_t *unused_dest = malloc(chunk_nbytes);
  bool *maskout = malloc(nblocks);
  if (unused_dest == NULL || maskout == NULL) {
    free(unused_dest);
    free(maskout);
    return BLOSC2_ERROR_MEMORY_ALLOC;
  }
  for (int32_t nblock = 0; nblock < nblocks; nblock++) {
    maskout[nblock] = (nblock < nblock_start) || (nblock > nblock_stop);
  }
  range_scatter scatter;
  scatter.dest = dest;
  scatter.start = chunk_start;
  scatter.stop = chunk_start + nbytes;
  int rc = schunk_decompress_masked(schunk, -1, chunk, cbytes, maskout, nblocks, range_scatter_postfilter,
                                    &scatter, unused_dest, chunk_nbytes);
  free(maskout);
  free(unused_dest);
  return rc < 0 ? rc : nbytes;
}


static int schunk_get_slice_buffer_unlocked(blosc2_schunk *schunk, int64_t start, int64_t stop, void *buffer,
                                            prefetch_batch *prefetch) {
  if (schunk->chunksize <= 0 || schunk->typesize <= 0) {
    BLOSC_TRACE_ERROR("schunk must have a positive chunksize and typesize.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  int64_t byte_start;
  int64_t slice_nbytes;
  int rc_range = slice_byte_range(schunk, start, stop, &byte_start, NULL, &slice_nbytes);
  if (rc_range < 0) {
    return rc_range;
  }
  int64_t nchunk_start = byte_start / schunk->chunksize;
  int64_t chunk_offset = byte_start % schunk->chunksize;  // 0 <= chunk_offset < chunksize
  int32_t chunk_start = (int32_t) chunk_offset;  // 0 indexed
  // 0 indexed: the first chunk is read whole unless the slice ends inside it.  Comparing
  // against the slice, not against nchunk_start * chunksize, keeps this exact without
  // multiplying an unbounded item count by the chunk size.
  int32_t chunk_stop = (slice_nbytes >= (int64_t) schunk->chunksize - chunk_offset)
                       ? schunk->chunksize
                       : (int32_t) (chunk_offset + slice_nbytes);

  uint8_t *dst_ptr = (uint8_t *) buffer;
  bool needs_free;
  uint8_t *chunk;
  int32_t cbytes;
  int64_t nchunk = nchunk_start;
  int64_t nbytes_read = 0;
  int32_t nbytes;
  int32_t chunksize = schunk->chunksize;

  while (nbytes_read < slice_nbytes) {
    prefetch_batch_wait(prefetch, nchunk);
    cbytes = blosc2_schunk_get_lazychunk(schunk, nchunk, &chunk, &needs_free);
    if (cbytes < 0) {
      BLOSC_TRACE_ERROR("Cannot get lazychunk ('%" PRId64 "').", nchunk);
      return BLOSC2_ERROR_FAILURE;
    }
    int32_t blocksize = sw32_(chunk + BLOSC2_CHUNK_BLOCKSIZE);
    if (blocksize <= 0) {
      BLOSC_TRACE_ERROR("Corrupted chunk blocksize %d.", blocksize);
      if (needs_free) {
        free(chunk);
      }
      return BLOSC2_ERROR_DATA;
    }

    if (nchunk == (schunk->nchunks - 1) && schunk->nbytes % schunk->chunksize != 0) {
      chunksize = (int32_t) (schunk->nbytes % schunk->chunksize);
    }
    if (chunksize <= 0) {
      BLOSC_TRACE_ERROR("Corrupted chunksize %d.", chunksize);
      if (needs_free) {
        free(chunk);
      }
      return BLOSC2_ERROR_DATA;
    }

    if (chunk_start == 0 && chunk_stop == chunksize) {
      // Avoid memcpy
      nbytes = blosc2_decompress_ctx(schunk->dctx, chunk, cbytes, dst_ptr, chunksize);
      if (nbytes < 0) {
        BLOSC_TRACE_ERROR("Cannot decompress chunk ('%" PRId64 "').", nchunk);
        if (needs_free) {
          free(chunk);
        }
        return BLOSC2_ERROR_FAILURE;
      }
    }
    else {
      int32_t nbytes_wanted = chunk_stop - chunk_start;
      if (use_masked_slice_read(schunk, chunk, cbytes, blocksize, chunk_start, nbytes_wanted)) {
        nbytes = masked_slice_read(schunk, chunk, cbytes, blocksize, chunk_start, nbytes_wanted, dst_ptr);
        if (nbytes < 0) {
          BLOSC_TRACE_ERROR("Cannot decompress chunk ('%" PRId64 "').", nchunk);
          if (needs_free) {
            free(chunk);
          }
          return BLOSC2_ERROR_FAILURE;
        }
      }
      else {
        /* Few blocks to read; use a getitem call.  Counting in bytes
           keeps this right for typesizes above BLOSC_MAX_TYPESIZE, which chunks
           record as 1. */
        nbytes = blosc2_getitem_bytes_ctx(schunk->dctx, chunk, cbytes, chunk_start,
                                          nbytes_wanted, dst_ptr, nbytes_wanted);
        if (nbytes < 0) {
          BLOSC_TRACE_ERROR("Cannot get item from ('%" PRId64 "') chunk.", nchunk);
          if (needs_free) {
            free(chunk);
          }
          return BLOSC2_ERROR_FAILURE;
        }
        if (nbytes != nbytes_wanted) {
          BLOSC_TRACE_ERROR("Short read (%d out of %d bytes) in ('%" PRId64 "') chunk.",
                            nbytes, nbytes_wanted, nchunk);
          if (needs_free) {
            free(chunk);
          }
          return BLOSC2_ERROR_FAILURE;
        }
      }
    }

    dst_ptr += nbytes;
    nbytes_read += nbytes;
    nchunk++;

    if (needs_free) {
      free(chunk);
    }
    chunk_start = 0;
    // What is left of the slice, capped at one chunk: the same as byte_stop % chunksize
    // without multiplying the next chunk index by the chunk size.
    int64_t remaining = slice_nbytes - nbytes_read;
    chunk_stop = remaining >= chunksize ? chunksize : (int32_t) remaining;
  }

  return BLOSC2_ERROR_SUCCESS;
}


/* Start reading the chunks of items [start, stop) of a super-chunk in a frame on disk ahead (see
   blosc2_set_prefetch()); NULL if read-ahead is off or does not apply */
static prefetch_batch* prefetch_items(blosc2_schunk *schunk, int64_t start, int64_t stop) {
  if (!prefetch_applies((blosc2_frame_s *) schunk->frame) || schunk->chunksize <= 0 || stop <= start) {
    return NULL;
  }
  int64_t *nchunks = NULL;
  int64_t n = schunk_get_slice_nchunks(schunk, start, stop, &nchunks);
  prefetch_batch *batch = prefetch_batch_new((blosc2_frame_s *) schunk->frame, nchunks, n, NULL, 0);
  free(nchunks);
  return batch;
}


int blosc2_schunk_get_slice_buffer(blosc2_schunk *schunk, int64_t start, int64_t stop, void *buffer) {
  BLOSC_ERROR_NULL(schunk, BLOSC2_ERROR_NULL_POINTER);
  BLOSC_ERROR_NULL(buffer, BLOSC2_ERROR_NULL_POINTER);
  if (start < 0 || stop < start) {
    BLOSC_TRACE_ERROR("Invalid slice bounds (start=%" PRId64 ", stop=%" PRId64 ").", start, stop);
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  if (stop == start) {
    return BLOSC2_ERROR_SUCCESS;
  }
  if (schunk->typesize <= 0) {
    BLOSC_TRACE_ERROR("schunk must have a positive typesize.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  if (schunk->chunksize <= 0) {
    BLOSC_TRACE_ERROR("blosc2_schunk_get_slice_buffer does not support variable-length chunks yet.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }

  // With locking on, hold the shared frame lock from the refresh to the last chunk read, as
  // b2nd_get_slice_cbuffer() does: with a lock per chunk access, a writer could change the
  // frame between two chunks of the slice, or between reading a lazy chunk and its blocks.
  // Unlocked handles keep SWMR's transient errors, and skip the refresh.
  blosc2_frame_s *frame = (blosc2_frame_s *) schunk->frame;
  int rc = frame_lock(frame, false);
  if (rc < 0) {
    return rc;
  }
  if (frame != NULL && frame->locking) {
    rc = frame_check_stale(frame);
  }
  if (rc >= 0) {
    prefetch_batch *prefetch = prefetch_items(schunk, start, stop);
    rc = schunk_get_slice_buffer_unlocked(schunk, start, stop, buffer, prefetch);
    prefetch_batch_free(prefetch);
  }
  frame_unlock(frame);
  return rc;
}


typedef struct {
  int64_t coord;
  int64_t out_index;
} sparse_coord_entry;

typedef struct {
  int64_t nchunk;
  uint8_t *chunk;
  int cbytes;
  bool needs_free;
} sparse_chunk_entry;

typedef struct {
  int64_t first;
  int64_t count;
  int64_t chunk_index;
  int32_t nblock;
} sparse_block_task;

typedef struct {
  const sparse_coord_entry *entries;
  const sparse_block_task *tasks;
  const sparse_chunk_entry *chunks;
  int64_t ntasks;
  uint8_t *buffer;
  int32_t typesize;
  int32_t blocksize;
  int64_t chunk_nitems;
  int64_t next_task;
  int error;
  blosc2_pthread_mutex_t mutex;
} sparse_work;

typedef struct {
  sparse_work *work;
  blosc2_context *dctx;
  uint8_t *block;
} sparse_worker;

static int sparse_coord_entry_cmp(const void *a, const void *b) {
  const sparse_coord_entry *ea = (const sparse_coord_entry *)a;
  const sparse_coord_entry *eb = (const sparse_coord_entry *)b;
  if (ea->coord < eb->coord) return -1;
  if (ea->coord > eb->coord) return 1;
  if (ea->out_index < eb->out_index) return -1;
  if (ea->out_index > eb->out_index) return 1;
  return 0;
}

static void sparse_work_set_error(sparse_work *work, int error) {
  blosc2_pthread_mutex_lock(&work->mutex);
  if (work->error == 0) {
    work->error = error;
  }
  blosc2_pthread_mutex_unlock(&work->mutex);
}

static void sparse_worker_func(void *arg) {
  sparse_worker *worker = (sparse_worker *)arg;
  sparse_work *work = worker->work;

  while (true) {
    blosc2_pthread_mutex_lock(&work->mutex);
    if (work->error < 0 || work->next_task >= work->ntasks) {
      blosc2_pthread_mutex_unlock(&work->mutex);
      break;
    }
    int64_t task_index = work->next_task++;
    blosc2_pthread_mutex_unlock(&work->mutex);

    const sparse_block_task *task = &work->tasks[task_index];
    const sparse_chunk_entry *chunk_entry = &work->chunks[task->chunk_index];
    int nbytes = blosc2_decompress_block_ctx(worker->dctx, chunk_entry->chunk, chunk_entry->cbytes,
                                             task->nblock, worker->block, work->blocksize);
    if (nbytes < 0) {
      sparse_work_set_error(work, nbytes);
      break;
    }

    for (int64_t i = task->first; i < task->first + task->count; ++i) {
      const sparse_coord_entry *entry = &work->entries[i];
      int64_t item_in_chunk = entry->coord % work->chunk_nitems;
      int64_t byte_in_chunk = item_in_chunk * work->typesize;
      int32_t block_offset = (int32_t)(byte_in_chunk % work->blocksize);
      if (block_offset < 0 || block_offset > nbytes - work->typesize) {
        sparse_work_set_error(work, BLOSC2_ERROR_DATA);
        return;
      }
      memcpy(work->buffer + entry->out_index * work->typesize,
             worker->block + block_offset,
             (size_t)work->typesize);
    }
  }

  return;
}

static int schunk_get_sparse_getitem(blosc2_schunk *schunk, int64_t ncoords, const int64_t* coords, void *buffer) {
  int64_t nitems = schunk->nbytes / schunk->typesize;
  int64_t chunk_nitems = schunk->chunksize / schunk->typesize;
  uint8_t *dst_ptr = (uint8_t *)buffer;

  for (int64_t i = 0; i < ncoords; ++i) {
    int64_t coord = coords[i];
    if (coord < 0 || coord >= nitems) {
      BLOSC_TRACE_ERROR("Coordinate out of bounds.");
      return BLOSC2_ERROR_INVALID_PARAM;
    }

    int64_t nchunk = coord / chunk_nitems;
    // count in bytes, so that a typesize above BLOSC_MAX_TYPESIZE (which chunks
    // record as 1) needs no special casing here
    int32_t start = (int32_t)((coord % chunk_nitems) * schunk->typesize);
    uint8_t *chunk = NULL;
    bool needs_free = false;
    int cbytes = blosc2_schunk_get_lazychunk(schunk, nchunk, &chunk, &needs_free);
    if (cbytes <= 0) {
      BLOSC_TRACE_ERROR("Cannot get lazychunk ('%" PRId64 "').", nchunk);
      return BLOSC2_ERROR_FAILURE;
    }

    int nbytes = blosc2_getitem_bytes_ctx(schunk->dctx, chunk, cbytes, start,
                                          schunk->typesize, dst_ptr, schunk->typesize);
    if (needs_free) {
      free(chunk);
    }
    if (nbytes != schunk->typesize) {
      BLOSC_TRACE_ERROR("Cannot get item from ('%" PRId64 "') chunk.", nchunk);
      return BLOSC2_ERROR_FAILURE;
    }
    dst_ptr += schunk->typesize;
  }

  return BLOSC2_ERROR_SUCCESS;
}

int blosc2_schunk_get_sparse_buffer(blosc2_schunk *schunk, int64_t ncoords, const int64_t* coords, void *buffer) {
  if (schunk == NULL) {
    BLOSC_TRACE_ERROR("schunk must not be NULL.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  if (ncoords < 0) {
    BLOSC_TRACE_ERROR("ncoords must be non-negative.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  if (ncoords == 0) {
    return BLOSC2_ERROR_SUCCESS;
  }
  if (coords == NULL || buffer == NULL) {
    BLOSC_TRACE_ERROR("coords and buffer must not be NULL when ncoords > 0.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  if (schunk->typesize <= 0) {
    BLOSC_TRACE_ERROR("schunk must have a positive typesize.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  if (schunk->chunksize <= 0) {
    BLOSC_TRACE_ERROR("blosc2_schunk_get_sparse_buffer does not support variable-length chunks yet.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  if (schunk->blocksize <= 0 || (schunk->flags2 & BLOSC2_VL_BLOCKS)) {
    BLOSC_TRACE_ERROR("blosc2_schunk_get_sparse_buffer does not support variable-length blocks yet.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  if ((schunk->chunksize % schunk->typesize) != 0 || (schunk->blocksize % schunk->typesize) != 0) {
    BLOSC_TRACE_ERROR("chunksize and blocksize must be multiples of typesize.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }

  if (filters_contain(schunk->filters, BLOSC_DELTA) ||
      (schunk->dctx != NULL && schunk->dctx->postfilter != NULL)) {
    return schunk_get_sparse_getitem(schunk, ncoords, coords, buffer);
  }
  if (ncoords <= 1) {
    return schunk_get_sparse_getitem(schunk, ncoords, coords, buffer);
  }

  int rc = BLOSC2_ERROR_SUCCESS;
  int64_t nitems = schunk->nbytes / schunk->typesize;
  int64_t chunk_nitems = schunk->chunksize / schunk->typesize;
  sparse_coord_entry *entries = NULL;
  sparse_block_task *tasks = NULL;
  sparse_chunk_entry *chunks = NULL;
  sparse_worker *workers = NULL;
  int16_t nthreads = 1;
  int64_t ntasks = 0;
  int64_t nchunks = 0;
  sparse_work work;
  memset(&work, 0, sizeof(work));

  if (chunk_nitems <= 0 || chunk_nitems > INT32_MAX) {
    BLOSC_TRACE_ERROR("Invalid chunk item count.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }

  entries = calloc((size_t)ncoords, sizeof(sparse_coord_entry));
  if (entries == NULL) {
    rc = BLOSC2_ERROR_MEMORY_ALLOC;
    goto cleanup;
  }

  for (int64_t i = 0; i < ncoords; ++i) {
    int64_t coord = coords[i];
    if (coord < 0 || coord >= nitems) {
      BLOSC_TRACE_ERROR("Coordinate out of bounds.");
      rc = BLOSC2_ERROR_INVALID_PARAM;
      goto cleanup;
    }
    entries[i].coord = coord;
    entries[i].out_index = i;
  }

  qsort(entries, (size_t)ncoords, sizeof(sparse_coord_entry), sparse_coord_entry_cmp);

  /* First pass over sorted entries: count touched chunks and selected block tasks. */
  for (int64_t i = 0; i < ncoords;) {
    int64_t nchunk = entries[i].coord / chunk_nitems;
    ++nchunks;
    while (i < ncoords && entries[i].coord / chunk_nitems == nchunk) {
      int64_t item_in_chunk = entries[i].coord % chunk_nitems;
      int64_t byte_in_chunk = item_in_chunk * schunk->typesize;
      int32_t nblock = (int32_t)(byte_in_chunk / schunk->blocksize);
      while (i < ncoords &&
             entries[i].coord / chunk_nitems == nchunk &&
             (int32_t)(((entries[i].coord % chunk_nitems) * schunk->typesize) / schunk->blocksize) == nblock) {
        ++i;
      }
      ++ntasks;
    }
  }

  tasks = calloc((size_t)ntasks, sizeof(sparse_block_task));
  chunks = calloc((size_t)nchunks, sizeof(sparse_chunk_entry));
  if (tasks == NULL || chunks == NULL) {
    rc = BLOSC2_ERROR_MEMORY_ALLOC;
    goto cleanup;
  }

  /* Second pass: fetch touched chunks and build one task per selected block. */
  int64_t chunk_index = 0;
  int64_t task_index = 0;
  for (int64_t i = 0; i < ncoords;) {
    int64_t nchunk = entries[i].coord / chunk_nitems;
    uint8_t *chunk = NULL;
    bool needs_free = false;
    int cbytes = blosc2_schunk_get_lazychunk(schunk, nchunk, &chunk, &needs_free);
    if (cbytes <= 0) {
      BLOSC_TRACE_ERROR("Cannot get lazychunk ('%" PRId64 "').", nchunk);
      rc = BLOSC2_ERROR_FAILURE;
      goto cleanup;
    }
    chunks[chunk_index].nchunk = nchunk;
    chunks[chunk_index].chunk = chunk;
    chunks[chunk_index].cbytes = cbytes;
    chunks[chunk_index].needs_free = needs_free;

    while (i < ncoords && entries[i].coord / chunk_nitems == nchunk) {
      int64_t item_in_chunk = entries[i].coord % chunk_nitems;
      int64_t byte_in_chunk = item_in_chunk * schunk->typesize;
      int32_t nblock = (int32_t)(byte_in_chunk / schunk->blocksize);
      int64_t first = i;
      while (i < ncoords &&
             entries[i].coord / chunk_nitems == nchunk &&
             (int32_t)(((entries[i].coord % chunk_nitems) * schunk->typesize) / schunk->blocksize) == nblock) {
        ++i;
      }
      tasks[task_index].first = first;
      tasks[task_index].count = i - first;
      tasks[task_index].chunk_index = chunk_index;
      tasks[task_index].nblock = nblock;
      ++task_index;
    }
    ++chunk_index;
  }

  nthreads = schunk->dctx != NULL ? schunk->dctx->nthreads : blosc2_get_nthreads();
  if (nthreads < 1) {
    nthreads = 1;
  }
  if ((int64_t)nthreads > ntasks) {
    nthreads = (int16_t)ntasks;
  }

  workers = calloc((size_t)nthreads, sizeof(sparse_worker));
  if (workers == NULL) {
    rc = BLOSC2_ERROR_MEMORY_ALLOC;
    goto cleanup;
  }

  work.entries = entries;
  work.tasks = tasks;
  work.chunks = chunks;
  work.ntasks = ntasks;
  work.buffer = (uint8_t *)buffer;
  work.typesize = schunk->typesize;
  work.blocksize = schunk->blocksize;
  work.chunk_nitems = chunk_nitems;
  work.next_task = 0;
  work.error = 0;
  blosc2_pthread_mutex_init(&work.mutex, NULL);

  for (int16_t i = 0; i < nthreads; ++i) {
    blosc2_dparams dparams = BLOSC2_DPARAMS_DEFAULTS;
    dparams.nthreads = 1;
    dparams.schunk = schunk;
    workers[i].work = &work;
    workers[i].dctx = blosc2_create_dctx(dparams);
    workers[i].block = malloc((size_t)schunk->blocksize);
    if (workers[i].dctx == NULL || workers[i].block == NULL) {
      rc = BLOSC2_ERROR_MEMORY_ALLOC;
      goto cleanup_work_mutex;
    }
  }

  if (nthreads == 1) {
    sparse_worker_func(&workers[0]);
  }
  else {
    int err = blosc2_run_parallel(nthreads, sparse_worker_func, sizeof(sparse_worker), workers);
    if (err < 0) {
      sparse_work_set_error(&work, err);
    }
  }

  if (work.error < 0) {
    rc = work.error;
  }

cleanup_work_mutex:
  blosc2_pthread_mutex_destroy(&work.mutex);
cleanup:
  if (workers != NULL) {
    int16_t nworkers = nthreads > 0 ? nthreads : 1;
    for (int16_t i = 0; i < nworkers; ++i) {
      if (workers[i].dctx != NULL) {
        blosc2_free_ctx(workers[i].dctx);
      }
      free(workers[i].block);
    }
  }
  if (chunks != NULL) {
    for (int64_t i = 0; i < nchunks; ++i) {
      if (chunks[i].needs_free) {
        free(chunks[i].chunk);
      }
    }
  }
  free(workers);
  free(chunks);
  free(tasks);
  free(entries);

  return rc;
}


static int schunk_set_slice_buffer(blosc2_schunk *schunk, int64_t start, int64_t stop, void *buffer) {
  BLOSC_ERROR_NULL(schunk, BLOSC2_ERROR_NULL_POINTER);
  BLOSC_ERROR_NULL(buffer, BLOSC2_ERROR_NULL_POINTER);
  if (start < 0 || stop < start) {
    BLOSC_TRACE_ERROR("Invalid slice bounds (start=%" PRId64 ", stop=%" PRId64 ").", start, stop);
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  if (stop == start) {
    return BLOSC2_ERROR_SUCCESS;
  }
  if (schunk->typesize <= 0) {
    BLOSC_TRACE_ERROR("schunk must have a positive typesize.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  if (schunk->chunksize <= 0) {
    BLOSC_TRACE_ERROR("blosc2_schunk_set_slice_buffer does not support variable-length chunks yet.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }

  int64_t byte_start;
  int64_t slice_nbytes;
  int rc_range = slice_byte_range(schunk, start, stop, &byte_start, NULL, &slice_nbytes);
  if (rc_range < 0) {
    return rc_range;
  }
  int64_t nchunk_start = byte_start / schunk->chunksize;
  int64_t chunk_offset = byte_start % schunk->chunksize;  // 0 <= chunk_offset < chunksize
  int32_t chunk_start = (int32_t) chunk_offset;
  int32_t chunk_stop = (slice_nbytes >= (int64_t) schunk->chunksize - chunk_offset)
                       ? schunk->chunksize
                       : (int32_t) (chunk_offset + slice_nbytes);

  uint8_t *src_ptr = (uint8_t *) buffer;
  int64_t nchunk = nchunk_start;
  int64_t nbytes_written = 0;
  int32_t nbytes;
  uint8_t *data = malloc(schunk->chunksize);
  if (data == NULL) {
    BLOSC_TRACE_ERROR("Cannot allocate temporary buffer.");
    return BLOSC2_ERROR_MEMORY_ALLOC;
  }
  int64_t nchunks;
  int32_t chunksize = schunk->chunksize;

  while (nbytes_written < slice_nbytes) {
    if (chunksize <= 0) {
      BLOSC_TRACE_ERROR("Corrupted chunksize %d.", chunksize);
      free(data);
      return BLOSC2_ERROR_DATA;
    }
    if (chunk_start == 0 &&
        (chunk_stop == schunk->chunksize || chunk_stop == schunk->nbytes % schunk->chunksize)) {
      if (chunk_stop == schunk->nbytes % schunk->chunksize) {
        chunksize = chunk_stop;
      }
      nchunks = schunk_compress_store(schunk, nchunk, src_ptr, chunksize, WRITE_UPDATE,
                                      "blosc2_schunk_set_slice_buffer");
      if (nchunks != schunk->nchunks) {
        BLOSC_TRACE_ERROR("Cannot update chunk ('%" PRId64 "').", nchunk);
        free(data);
        return nchunks < 0 ? (int) nchunks : BLOSC2_ERROR_CHUNK_UPDATE;
      }
    }
    else {
      nbytes = blosc2_schunk_decompress_chunk(schunk, nchunk, data, schunk->chunksize);
      if (nbytes < 0) {
        BLOSC_TRACE_ERROR("Cannot decompress chunk ('%" PRId64 "').", nchunk);
        free(data);
        return BLOSC2_ERROR_FAILURE;
      }
      memcpy(&data[chunk_start], src_ptr, chunk_stop - chunk_start);
      nchunks = schunk_compress_store(schunk, nchunk, data, nbytes, WRITE_UPDATE,
                                      "blosc2_schunk_set_slice_buffer");
      if (nchunks != schunk->nchunks) {
        BLOSC_TRACE_ERROR("Cannot update chunk ('%" PRId64 "').", nchunk);
        free(data);
        return nchunks < 0 ? (int) nchunks : BLOSC2_ERROR_CHUNK_UPDATE;
      }
    }
    nchunk++;
    nbytes_written += chunk_stop - chunk_start;
    src_ptr += chunk_stop - chunk_start;
    chunk_start = 0;
    int64_t remaining = slice_nbytes - nbytes_written;
    chunk_stop = remaining >= schunk->chunksize ? schunk->chunksize : (int32_t) remaining;
  }
  free(data);

  return BLOSC2_ERROR_SUCCESS;
}


int blosc2_schunk_set_slice_buffer(blosc2_schunk *schunk, int64_t start, int64_t stop, void *buffer) {
  BLOSC_ERROR_NULL(schunk, BLOSC2_ERROR_NULL_POINTER);
  // One exclusive lock and one compaction for all the chunks written (see blosc2_schunk_begin_updates())
  BLOSC_ERROR(blosc2_schunk_begin_updates(schunk));
  int rc = schunk_set_slice_buffer(schunk, start, stop, buffer);
  int end_rc = blosc2_schunk_end_updates(schunk);
  return rc < 0 ? rc : end_rc;
}


int64_t schunk_get_slice_nchunks(blosc2_schunk *schunk, int64_t start, int64_t stop, int64_t **chunks_idx) {
  BLOSC_ERROR_NULL(schunk, BLOSC2_ERROR_NULL_POINTER);
  BLOSC_ERROR_NULL(chunks_idx, BLOSC2_ERROR_NULL_POINTER);
  if (start < 0 || stop < start) {
    BLOSC_TRACE_ERROR("Invalid slice bounds (start=%" PRId64 ", stop=%" PRId64 ").", start, stop);
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  if (schunk->nchunks == 0 || stop == start) {
    *chunks_idx = NULL;
    return 0;
  }
  if (schunk->typesize <= 0) {
    BLOSC_TRACE_ERROR("schunk must have a positive typesize.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  if (schunk->chunksize <= 0) {
    BLOSC_TRACE_ERROR("schunk_get_slice_nchunks does not support variable-length chunks yet.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  int64_t byte_start;
  int64_t byte_stop;
  int rc_range = slice_byte_range(schunk, start, stop, &byte_start, &byte_stop, NULL);
  if (rc_range < 0) {
    return rc_range;
  }
  int64_t nchunk_start = byte_start / schunk->chunksize;
  int64_t nchunk_stop = byte_stop / schunk->chunksize;
  if (byte_stop % schunk->chunksize != 0) {
    nchunk_stop++;
  }
  int64_t nchunk = nchunk_start;
  int64_t nchunks = nchunk_stop - nchunk_start;
  if (nchunks <= 0) {
    *chunks_idx = NULL;
    return 0;
  }
  size_t idx_nbytes;
  /* The cast to size_t below would truncate the count on a 32-bit build, so
     compare it with what an allocation can hold before casting. */
  if ((uint64_t) nchunks > SIZE_MAX / sizeof(int64_t) ||
      !blosc2_checked_mul_size((size_t) nchunks, sizeof(int64_t), &idx_nbytes)) {
    BLOSC_TRACE_ERROR("The slice [%" PRId64 ", %" PRId64 ") spans too many chunks to index.",
                      start, stop);
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  *chunks_idx = malloc(idx_nbytes);
  if (*chunks_idx == NULL) {
    BLOSC_TRACE_ERROR("Cannot allocate the %" PRId64 " chunk indexes of the slice.", nchunks);
    return BLOSC2_ERROR_MEMORY_ALLOC;
  }
  int64_t *ptr = *chunks_idx;
  for (int64_t i = 0; i < nchunks; ++i) {
    ptr[i] = nchunk;
    nchunk++;
  }
  return nchunks;
}

/* Reorder the chunk offsets of an existing super-chunk. */
int blosc2_schunk_reorder_offsets(blosc2_schunk *schunk, int64_t *offsets_order) {
  BLOSC_ERROR_NULL(schunk, BLOSC2_ERROR_NULL_POINTER);
  BLOSC_ERROR_NULL(offsets_order, BLOSC2_ERROR_NULL_POINTER);
  if (schunk->nchunks < 0) {
    BLOSC_TRACE_ERROR("Invalid number of chunks (%" PRId64 ").", schunk->nchunks);
    return BLOSC2_ERROR_DATA;
  }
  size_t index_check_nbytes;
  if ((uint64_t) schunk->nchunks > SIZE_MAX ||
      !blosc2_checked_mul_size((size_t) schunk->nchunks, sizeof(bool), &index_check_nbytes)) {
    BLOSC_TRACE_ERROR("Too many chunks to reorder (%" PRId64 ").", schunk->nchunks);
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  // Check that the offsets order are correct.  An empty super-chunk has nothing to
  // reorder, so it needs no index: keep accepting it, as it always did.
  bool *index_check = NULL;
  if (schunk->nchunks > 0) {
    index_check = (bool *) calloc((size_t) schunk->nchunks, sizeof(bool));
    if (index_check == NULL) {
      BLOSC_TRACE_ERROR("Cannot allocate the index check array.");
      return BLOSC2_ERROR_MEMORY_ALLOC;
    }
  }
  for (int64_t i = 0; i < schunk->nchunks; ++i) {
    int64_t index = offsets_order[i];
    if (index < 0 || index >= schunk->nchunks) {
      BLOSC_TRACE_ERROR("Index is out of range (negative or >= number of chunks).");
      free(index_check);
      return BLOSC2_ERROR_DATA;
    }
    if (index_check[index] == false) {
      index_check[index] = true;
    } else {
      BLOSC_TRACE_ERROR("Index is yet used.");
      free(index_check);
      return BLOSC2_ERROR_DATA;
    }
  }
  free(index_check);

  blosc2_frame_s* frame = (blosc2_frame_s*)schunk->frame;
  if (frame != NULL) {
    int rc = frame_lock(frame, true);
    if (rc < 0) {
      return rc;
    }
    rc = frame_reorder_offsets(frame, offsets_order, schunk);
    frame_unlock(frame);
    return rc;
  }
  uint8_t **offsets = schunk->data;

  // Make a copy of the chunk offsets and reorder it
  size_t offsets_nbytes;
  if ((uint64_t) schunk->nchunks > SIZE_MAX ||
      !blosc2_checked_mul_size((size_t) schunk->nchunks, sizeof(uint8_t *), &offsets_nbytes) ||
      schunk->data_len < offsets_nbytes) {
    BLOSC_TRACE_ERROR("Inconsistent chunk offsets storage (%zu bytes for %" PRId64 " chunks).",
                      schunk->data_len, schunk->nchunks);
    return BLOSC2_ERROR_DATA;
  }
  // An empty super-chunk has no offsets to copy, and its `data` pointer is NULL:
  // copying a zero length from a NULL source is undefined behaviour that the
  // sanitizers reject, so build the copy only when there is something in it.
  uint8_t **offsets_copy = NULL;
  if (offsets_nbytes > 0) {
    offsets_copy = malloc(offsets_nbytes);
    if (offsets_copy == NULL) {
      BLOSC_TRACE_ERROR("Cannot allocate a copy of the chunk offsets.");
      return BLOSC2_ERROR_MEMORY_ALLOC;
    }
    memcpy(offsets_copy, offsets, offsets_nbytes);
  }

  for (int64_t i = 0; i < schunk->nchunks; ++i) {
    offsets[i] = offsets_copy[offsets_order[i]];
  }
  free(offsets_copy);

  return 0;
}


// Get the length (in bytes) of the internal frame of the super-chunk
int64_t blosc2_schunk_frame_len(blosc2_schunk* schunk) {
  int64_t len;
  blosc2_frame_s* frame_s = (blosc2_frame_s*)(schunk->frame);
  if (frame_s != NULL) {
    len = frame_s->len;
  }
  else {
    // No attached frame, but we can still come with an estimate
    int64_t offsets_len;
    if (!blosc2_checked_mul_i64_nonneg(schunk->nchunks, (int64_t) sizeof(int64_t), &offsets_len) ||
        !blosc2_checked_add_i64(schunk->cbytes, offsets_len, &len)) {
      BLOSC_TRACE_ERROR("The frame length estimate does not fit in an int64.");
      len = INT64_MAX;
    }
  }

  return len;
}


/**
 * @brief Flush metalayers content into a possible attached frame.
 *
 * @param schunk The super-chunk to which the flush should be applied.
 *
 * @return If successful, a 0 is returned. Else, return a negative value.
 */
// Initially, this was a public function, but as it is really meant to be used only
// in the schunk_add_metalayer(), I decided to convert it into private and call it
// implicitly instead of requiring the user to do so.  The only drawback is that
// each add operation requires a complete frame re-build, but as users should need
// very few metalayers, this overhead should be negligible in practice.
int metalayer_flush(blosc2_schunk* schunk) {
  int rc = BLOSC2_ERROR_SUCCESS;
  blosc2_frame_s* frame = (blosc2_frame_s*)schunk->frame;
  if (frame == NULL) {
    return rc;
  }
  rc = frame_lock(frame, true);
  if (rc < 0) {
    return rc;
  }
  rc = frame_update_header(frame, schunk, true);
  if (rc < 0) {
    BLOSC_TRACE_ERROR("Unable to update metalayers into frame.");
    frame_unlock(frame);
    return rc;
  }
  rc = frame_update_trailer(frame, schunk);
  if (rc < 0) {
    BLOSC_TRACE_ERROR("Unable to update trailer into frame.");
    frame_unlock(frame);
    return rc;
  }
  frame_unlock(frame);
  return rc;
}


/* Add content into a new metalayer.
 *
 * If successful, return the index of the new metalayer.  Else, return a negative value.
 */
int blosc2_meta_add(blosc2_schunk *schunk, const char *name, uint8_t *content, int32_t content_len) {
  if (schunk == NULL || name == NULL) {
    BLOSC_TRACE_ERROR("Invalid parameters.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  int nmetalayer = blosc2_meta_exists(schunk, name);
  if (nmetalayer >= 0) {
    BLOSC_TRACE_ERROR("Metalayer \"%s\" already exists.", name);
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  if (schunk->nmetalayers >= BLOSC2_MAX_METALAYERS) {
    // schunk->metalayers[] has room for exactly BLOSC2_MAX_METALAYERS entries, and a
    // frame that declares that many fills it, so the next append would write past it.
    BLOSC_TRACE_ERROR("The number of metalayers for this schunk (%d) has been exceeded.",
                      BLOSC2_MAX_METALAYERS);
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  if (content_len < 0) {
    BLOSC_TRACE_ERROR("Metalayer content length must not be negative.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  if (content_len > 0 && content == NULL) {
    BLOSC_TRACE_ERROR("Metalayer content pointer must not be NULL when content length is positive.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }

  // Add the metalayer
  blosc2_metalayer *metalayer = malloc(sizeof(blosc2_metalayer));
  BLOSC_ERROR_NULL(metalayer, BLOSC2_ERROR_MEMORY_ALLOC);

  char* name_ = malloc(strlen(name) + 1);
  if (name_ == NULL) {
    free(metalayer);
    BLOSC_TRACE_ERROR("Unable to allocate metalayer name buffer.");
    return BLOSC2_ERROR_MEMORY_ALLOC;
  }
  strcpy(name_, name);
  metalayer->name = name_;

  uint8_t* content_buf = malloc((size_t)content_len);
  if (content_buf == NULL && content_len > 0) {
    free(name_);
    free(metalayer);
    BLOSC_TRACE_ERROR("Unable to allocate metalayer content buffer.");
    return BLOSC2_ERROR_MEMORY_ALLOC;
  }
  if (content_len > 0) {
    memcpy(content_buf, content, content_len);
  }
  metalayer->content = content_buf;
  metalayer->content_len = content_len;
  schunk->metalayers[schunk->nmetalayers] = metalayer;
  schunk->nmetalayers += 1;

  int rc = metalayer_flush(schunk);
  if (rc < 0) {
    return rc;
  }
  schunk->change_tick++;

  return schunk->nmetalayers - 1;
}


/* Update the content of an existing metalayer.
 *
 * If successful, return the index of the new metalayer.  Else, return a negative value.
 */
int blosc2_meta_update(blosc2_schunk *schunk, const char *name, uint8_t *content, int32_t content_len) {
  if (schunk == NULL || name == NULL) {
    BLOSC_TRACE_ERROR("Invalid parameters.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  int nmetalayer = blosc2_meta_exists(schunk, name);
  if (nmetalayer < 0) {
    BLOSC_TRACE_ERROR("Metalayer \"%s\" not found.", name);
    return nmetalayer;
  }
  if (content_len < 0) {
    BLOSC_TRACE_ERROR("Metalayer content length must not be negative.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  if (content_len > 0 && content == NULL) {
    BLOSC_TRACE_ERROR("Metalayer content pointer must not be NULL when content length is positive.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }

  blosc2_metalayer *metalayer = schunk->metalayers[nmetalayer];
  if (content_len > metalayer->content_len) {
    BLOSC_TRACE_ERROR("`content_len` cannot exceed the existing size of %d bytes.", metalayer->content_len);
    return nmetalayer;
  }

  // Update the contents of the metalayer
  if (content_len > 0) {
    memmove(metalayer->content, content, content_len);
  }

  // Update the metalayers in frame (as size has not changed, we don't need to update the trailer)
  blosc2_frame_s* frame = (blosc2_frame_s*)schunk->frame;
  if (frame != NULL) {
    int rc = frame_lock(frame, true);
    if (rc < 0) {
      return rc;
    }
    rc = frame_update_header(frame, schunk, false);
    frame_unlock(frame);
    if (rc < 0) {
      BLOSC_TRACE_ERROR("Unable to update meta info from frame.");
      return rc;
    }
  }
  schunk->change_tick++;

  return nmetalayer;
}


/* Find whether the schunk has a variable-length metalayer or not.
 *
 * If successful, return the index of the variable-length metalayer.  Else, return a negative value.
 */
int blosc2_vlmeta_exists(blosc2_schunk *schunk, const char *name) {
  if (strlen(name) > BLOSC2_METALAYER_NAME_MAXLEN) {
    BLOSC_TRACE_ERROR("Variable-length metalayer names cannot be larger than %d chars.", BLOSC2_METALAYER_NAME_MAXLEN);
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  // Re-sync the cached vlmetalayers if another handle rewrote the frame, so
  // that a vlmetalayer added or deleted elsewhere is (not) found.  The other
  // vlmeta entry points (add/get/update/delete) all pass through here, so
  // this is the single sync point for the vlmetalayers.
  if (schunk->frame != NULL) {
    int rc = frame_check_stale((blosc2_frame_s*)schunk->frame);
    if (rc < 0) {
      return rc;
    }
  }

  for (int nvlmetalayer = 0; nvlmetalayer < schunk->nvlmetalayers; nvlmetalayer++) {
    if (strcmp(name, schunk->vlmetalayers[nvlmetalayer]->name) == 0) {
      return nvlmetalayer;
    }
  }
  return BLOSC2_ERROR_NOT_FOUND;
}

int vlmetalayer_flush(blosc2_schunk* schunk) {
  int rc = BLOSC2_ERROR_SUCCESS;
  blosc2_frame_s* frame = (blosc2_frame_s*)schunk->frame;
  if (frame == NULL) {
    return rc;
  }
  rc = frame_lock(frame, true);
  if (rc < 0) {
    return rc;
  }
  rc = frame_update_header(frame, schunk, false);
  if (rc < 0) {
    BLOSC_TRACE_ERROR("Unable to update metalayers into frame.");
    frame_unlock(frame);
    return rc;
  }
  rc = frame_update_trailer(frame, schunk);
  if (rc < 0) {
    BLOSC_TRACE_ERROR("Unable to update trailer into frame.");
    frame_unlock(frame);
    return rc;
  }
  frame_unlock(frame);
  return rc;
}

/* The content of a variable-length metalayer is not chunk data, so it is
   compressed without the prefilter that `cparams` (often the super-chunk's own)
   may carry, and decompressed without the super-chunk's postfilter. */
static blosc2_context* vlmeta_create_cctx(const blosc2_cparams *cparams) {
  blosc2_cparams vlmeta_cparams = (cparams != NULL) ? *cparams : BLOSC2_CPARAMS_DEFAULTS;
  vlmeta_cparams.prefilter = NULL;
  vlmeta_cparams.preparams = NULL;
  return blosc2_create_cctx(vlmeta_cparams);
}

static blosc2_context* vlmeta_create_dctx(const blosc2_dparams *dparams) {
  blosc2_dparams vlmeta_dparams = *dparams;
  vlmeta_dparams.postfilter = NULL;
  vlmeta_dparams.postparams = NULL;
  return blosc2_create_dctx(vlmeta_dparams);
}

/* Add content into a new variable-length metalayer.
 *
 * If successful, return the index of the new variable-length metalayer.  Else, return a negative value.
 */
int blosc2_vlmeta_add(blosc2_schunk *schunk, const char *name, uint8_t *content, int32_t content_len,
                      blosc2_cparams *cparams) {
  if (schunk == NULL || name == NULL) {
    BLOSC_TRACE_ERROR("Invalid parameters.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  int nvlmetalayer = blosc2_vlmeta_exists(schunk, name);
  if (nvlmetalayer >= 0) {
    BLOSC_TRACE_ERROR("Variable-length metalayer \"%s\" already exists.", name);
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  if (schunk->nvlmetalayers >= BLOSC2_MAX_VLMETALAYERS) {
    // Same as in blosc2_meta_add(): schunk->vlmetalayers[] is full at this point, and
    // the store past it lands on nvlmetalayers itself.
    BLOSC_TRACE_ERROR("The number of variable-length metalayers for this schunk (%d) "
                      "has been exceeded.", BLOSC2_MAX_VLMETALAYERS);
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  if (content_len < 0) {
    BLOSC_TRACE_ERROR("Variable-length metalayer content length must not be negative.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  if (content_len > 0 && content == NULL) {
    BLOSC_TRACE_ERROR("Variable-length metalayer content pointer must not be NULL when content length is positive.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }

  // Add the vlmetalayer
  blosc2_metalayer *vlmetalayer = malloc(sizeof(blosc2_metalayer));
  BLOSC_ERROR_NULL(vlmetalayer, BLOSC2_ERROR_MEMORY_ALLOC);
  vlmetalayer->name = strdup(name);
  if (vlmetalayer->name == NULL) {
    free(vlmetalayer);
    BLOSC_TRACE_ERROR("Unable to allocate variable-length metalayer name buffer.");
    return BLOSC2_ERROR_MEMORY_ALLOC;
  }

  int64_t destsize = (int64_t)content_len + BLOSC2_MAX_OVERHEAD;
  if (destsize > INT32_MAX) {
    free(vlmetalayer->name);
    free(vlmetalayer);
    BLOSC_TRACE_ERROR("Variable-length metalayer size is too large.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  size_t destsize_sz = (size_t)destsize;
  uint8_t* content_buf = malloc(destsize_sz);
  if (content_buf == NULL) {
    free(vlmetalayer->name);
    free(vlmetalayer);
    BLOSC_TRACE_ERROR("Unable to allocate variable-length metalayer buffer.");
    return BLOSC2_ERROR_MEMORY_ALLOC;
  }

  blosc2_context *cctx = vlmeta_create_cctx(cparams);
  if (cctx == NULL) {
    free(content_buf);
    free(vlmetalayer->name);
    free(vlmetalayer);
    BLOSC_TRACE_ERROR("Error while creating the compression context");
    return BLOSC2_ERROR_NULL_POINTER;
  }

  int csize = blosc2_compress_ctx(cctx, content, content_len, content_buf, (int32_t)destsize);
  if (csize < 0) {
    blosc2_free_ctx(cctx);
    free(content_buf);
    free(vlmetalayer->name);
    free(vlmetalayer);
    BLOSC_TRACE_ERROR("Can not compress the `%s` variable-length metalayer.", name);
    return csize;
  }
  blosc2_free_ctx(cctx);

  uint8_t *compressed_buf = realloc(content_buf, csize);
  if (compressed_buf == NULL && csize > 0) {
    compressed_buf = content_buf;
  }
  vlmetalayer->content = compressed_buf;
  vlmetalayer->content_len = csize;
  schunk->vlmetalayers[schunk->nvlmetalayers] = vlmetalayer;
  schunk->nvlmetalayers += 1;

  // Propagate to frames
  int rc = vlmetalayer_flush(schunk);
  if (rc < 0) {
    schunk->nvlmetalayers -= 1;
    schunk->vlmetalayers[schunk->nvlmetalayers] = NULL;
    free(vlmetalayer->content);
    free(vlmetalayer->name);
    free(vlmetalayer);
    BLOSC_TRACE_ERROR("Can not propagate de `%s` variable-length metalayer to a frame.", name);
    return rc;
  }
  schunk->change_tick++;

  return schunk->nvlmetalayers - 1;
}


int blosc2_vlmeta_get(blosc2_schunk *schunk, const char *name, uint8_t **content,
                      int32_t *content_len) {
  if (schunk == NULL || name == NULL || content == NULL || content_len == NULL) {
    BLOSC_TRACE_ERROR("Invalid parameters.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  // blosc2_vlmeta_exists() re-syncs the cached vlmetalayers if another handle
  // rewrote the frame
  int nvlmetalayer = blosc2_vlmeta_exists(schunk, name);
  if (nvlmetalayer < 0) {
    BLOSC_TRACE_ERROR("User metalayer \"%s\" not found.", name);
    return nvlmetalayer;
  }
  blosc2_metalayer *meta = schunk->vlmetalayers[nvlmetalayer];
  // A vlmetalayer content is a Blosc2 chunk, and blosc2_cbuffer_sizes() reads a whole
  // BLOSC_MIN_HEADER_LENGTH header out of it without being told how long it is.  For a
  // frame-backed schunk the length comes from the trailer, which can declare any value
  // (get_vlmeta_from_trailer() allocates exactly that many bytes), so a content buffer
  // too short to hold a header has to be rejected before it is parsed.
  if (meta->content == NULL || meta->content_len < BLOSC_MIN_HEADER_LENGTH) {
    BLOSC_TRACE_ERROR("User metalayer \"%s\" is too short to hold a chunk header.", meta->name);
    return BLOSC2_ERROR_DATA;
  }
  int32_t nbytes, cbytes;
  blosc2_cbuffer_sizes(meta->content, &nbytes, &cbytes, NULL);
  if (cbytes != meta->content_len) {
    BLOSC_TRACE_ERROR("User metalayer \"%s\" is corrupted.", meta->name);
    return BLOSC2_ERROR_DATA;
  }
  if (nbytes < 0) {
    BLOSC_TRACE_ERROR("User metalayer \"%s\" has corrupted decompressed size %d.", meta->name, nbytes);
    return BLOSC2_ERROR_DATA;
  }
  *content_len = nbytes;
  if (nbytes == 0) {
    *content = NULL;
  } else {
    *content = malloc((size_t) nbytes);
    if (*content == NULL) {
      BLOSC_TRACE_ERROR("Unable to allocate variable-length metalayer content buffer.");
      *content_len = 0;
      return BLOSC2_ERROR_MEMORY_ALLOC;
    }
  }
  blosc2_context *dctx = vlmeta_create_dctx(schunk->storage->dparams);
  if (dctx == NULL) {
    if (*content != NULL) {
      free(*content);
      *content = NULL;
    }
    *content_len = 0;
    BLOSC_TRACE_ERROR("Error while creating the decompression context");
    return BLOSC2_ERROR_NULL_POINTER;
  }
  int nbytes_ = blosc2_decompress_ctx(dctx, meta->content, meta->content_len, *content, nbytes);
  blosc2_free_ctx(dctx);
  if (nbytes_ != nbytes) {
    if (*content != NULL) {
      free(*content);
      *content = NULL;
    }
    *content_len = 0;
    BLOSC_TRACE_ERROR("User metalayer \"%s\" is corrupted.", meta->name);
    return BLOSC2_ERROR_READ_BUFFER;
  }
  return nvlmetalayer;
}

int blosc2_vlmeta_update(blosc2_schunk *schunk, const char *name, uint8_t *content, int32_t content_len,
                         blosc2_cparams *cparams) {
  if (schunk == NULL || name == NULL) {
    BLOSC_TRACE_ERROR("Invalid parameters.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  int nvlmetalayer = blosc2_vlmeta_exists(schunk, name);
  if (nvlmetalayer < 0) {
    BLOSC_TRACE_ERROR("User vlmetalayer \"%s\" not found.", name);
    return nvlmetalayer;
  }
  if (content_len < 0) {
    BLOSC_TRACE_ERROR("Variable-length metalayer content length must not be negative.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  if (content_len > 0 && content == NULL) {
    BLOSC_TRACE_ERROR("Variable-length metalayer content pointer must not be NULL when content length is positive.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }

  blosc2_metalayer *vlmetalayer = schunk->vlmetalayers[nvlmetalayer];
  int64_t destsize = (int64_t)content_len + BLOSC2_MAX_OVERHEAD;
  if (destsize > INT32_MAX) {
    BLOSC_TRACE_ERROR("Variable-length metalayer size is too large.");
    return BLOSC2_ERROR_INVALID_PARAM;
  }
  size_t destsize_sz = (size_t)destsize;
  uint8_t* content_buf = malloc(destsize_sz);
  if (content_buf == NULL && content_len > 0) {
    BLOSC_TRACE_ERROR("Unable to allocate variable-length metalayer buffer.");
    return BLOSC2_ERROR_MEMORY_ALLOC;
  }

  blosc2_context *cctx = vlmeta_create_cctx(cparams);
  if (cctx == NULL) {
    free(content_buf);
    BLOSC_TRACE_ERROR("Error while creating the compression context");
    return BLOSC2_ERROR_NULL_POINTER;
  }

  int csize = blosc2_compress_ctx(cctx, content, content_len, content_buf, (int32_t)destsize);
  if (csize < 0) {
    blosc2_free_ctx(cctx);
    free(content_buf);
    BLOSC_TRACE_ERROR("Can not compress the `%s` variable-length metalayer.", name);
    return csize;
  }
  blosc2_free_ctx(cctx);

  uint8_t* compressed_buf = realloc(content_buf, csize);
  if (compressed_buf == NULL && csize > 0) {
    compressed_buf = content_buf;
  }
  uint8_t* old_content = vlmetalayer->content;
  vlmetalayer->content = compressed_buf;
  vlmetalayer->content_len = csize;
  free(old_content);

  // Propagate to frames
  int rc = vlmetalayer_flush(schunk);
  if (rc < 0) {
    BLOSC_TRACE_ERROR("Can not propagate de `%s` variable-length metalayer to a frame.", name);
    return rc;
  }
  schunk->change_tick++;

  return nvlmetalayer;
}

int blosc2_vlmeta_delete(blosc2_schunk *schunk, const char *name) {
  int nvlmetalayer = blosc2_vlmeta_exists(schunk, name);
  if (nvlmetalayer < 0) {
    BLOSC_TRACE_ERROR("User vlmetalayer \"%s\" not found.", name);
    return nvlmetalayer;
  }

  blosc2_metalayer *vlmetalayer = schunk->vlmetalayers[nvlmetalayer];
  for (int i = nvlmetalayer; i < (schunk->nvlmetalayers - 1); i++) {
    schunk->vlmetalayers[i] = schunk->vlmetalayers[i + 1];
  }
  schunk->vlmetalayers[schunk->nvlmetalayers - 1] = NULL;
  free(vlmetalayer->name);
  free(vlmetalayer->content);
  free(vlmetalayer);
  schunk->nvlmetalayers--;

  // Propagate to frames
  int rc = vlmetalayer_flush(schunk);
  if (rc < 0) {
    BLOSC_TRACE_ERROR("Can not propagate de `%s` variable-length metalayer to a frame.", name);
    return rc;
  }
  schunk->change_tick++;

  return schunk->nvlmetalayers;
}


int blosc2_vlmeta_get_names(blosc2_schunk *schunk, char **names) {
  int16_t nvlmetalayers = schunk->nvlmetalayers;

  for (int i = 0; i < nvlmetalayers; ++i) {
    names[i] = schunk->vlmetalayers[i]->name;
  }

  return nvlmetalayers;
}
