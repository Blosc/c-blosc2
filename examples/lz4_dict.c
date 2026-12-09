/*
  Copyright (c) 2026  Blosc Development Team <blosc@blosc.org>
  https://blosc.org
  License: BSD 3-Clause (see LICENSE.txt)

  Example program demonstrating use of the Blosc LZ4/LZ4HC
  dictionary.
*/

#include <inttypes.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "blosc2.h"

#define PAYLOAD_CAP 8192

/*
 * Builds a char payload, representing patterned JSON records,
 * to be compressed into chunks. With the LZ4 codec in use,
 * this will also be sampled for the codec dictionary.

 * Note that payloads used with LZ4:
 * 1. To be useful for the codec, should contain patterns
 *    repeated throughout the chunk.
 * 2. Must be >=5120 bytes, otherwise Blosc2 will fall back to
 *    ordinary compression. (Blosc2 caps the dictionary at
 *    5% of the payload size, and falls back if that cap is
 *    below BLOSC2_MINUSEFULDICT=256 bytes).
 */
int32_t build_chunk_payload(char* payload, size_t payload_cap, int start_id) {
  int32_t payload_len = 0;
  for (int i = 0; i < 128; ++i) {
    int user_id = i + start_id;
    int written = snprintf(
        payload + payload_len, payload_cap - (size_t)payload_len,
        "{\"user_id\":\"%03d\",\"vegetarian\":\"%s\",\"vegan\":\"%s\"}\n",
        user_id,
        (user_id % 3 == 0) ? "yes" : "no",
        (user_id % 9 == 0) ? "yes" : "no");

    if (written <= 0 || (size_t)written >= payload_cap - (size_t)payload_len) {
      return -1;
    }
    payload_len += (int32_t)written;
  }
  return payload_len;
}

int print_and_validate_chunk(blosc2_schunk* schunk, int nchunk, const char* expected_string) {
  int32_t chunk_nbytes = (int32_t)strlen(expected_string) + 1;
  char *buffer = malloc(chunk_nbytes);
  if (buffer == NULL) {
    fprintf(stderr, "failed to allocate decompression buffer\n");
    return -1;
  }

  int32_t dsize = blosc2_schunk_decompress_chunk(schunk, nchunk, buffer, chunk_nbytes);

  if (dsize != (int32_t)strlen(expected_string) + 1) {
    fprintf(stderr, "unexpected decompression size %d for chunk: %d.\n", dsize, nchunk);
    free(buffer);
    return -1;
  }
  if (memcmp(buffer, expected_string, (size_t)chunk_nbytes) != 0) {
    fprintf(stderr, "unexpected decompressed data in chunk: %d.\n", nchunk);
    free(buffer);
    return -2;
  }

  printf("  chunk %d (uncompressed: %d bytes, first record: \"%.*s\")\n",
       nchunk, dsize, (int)strcspn(buffer, "\n"), buffer);

  free(buffer);
  return 0;
}

/* 
 * Use the public blosc2_schunk_get_cparams() API to inspect
 * the schunk’s current compression settings, including after
 * reopening. It allocates a parameter struct that the caller
 * must free.
 */
int get_use_dict(blosc2_schunk* schunk) {
  blosc2_cparams *cparams = NULL; 
  int rc = blosc2_schunk_get_cparams(schunk, &cparams);
  if (rc != 0) {
    fprintf(stderr, "failed to retrieve cparams\n");
    return rc;
  }

  int use_dict = cparams->use_dict;
  free(cparams);
  return use_dict;
}

int print_and_validate_schunk(blosc2_schunk* schunk, size_t nchunks, char* expected_results[]) {
  int use_dict = get_use_dict(schunk);
  if (use_dict < 0) {
    return use_dict;
  } else if (use_dict != 1) {
    fprintf(stderr, "unexpected value for use_dict=%d\n", use_dict);
    return -1;
  }

  printf("  use_dict: %5d (<- dictionary boolean)\n", use_dict);
  printf("  cbytes:   %5" PRIi64 " (<- sum of each chunk's compressed bytes)\n", schunk->cbytes);
  printf("  nbytes:   %5" PRIi64 " (<- sum of each chunk's uncompressed bytes)\n", schunk->nbytes);

  int rc = 0;
  for (size_t i = 0; i < nchunks; i++) {
    const char* expected_result = expected_results[i];
    rc = print_and_validate_chunk(schunk, i, expected_result);
    if (rc < 0) {
      return rc;
    }
  }

  return 0;
}

int main(void) {
  int rc = 1;

  const char *urlpath = "lz4_dict_example.b2frame";
  blosc2_schunk *schunk = NULL;

  char chunk_one_buffer[PAYLOAD_CAP];
  char chunk_two_buffer[PAYLOAD_CAP];
  char chunk_three_buffer[PAYLOAD_CAP];
  char* chunk_buffers[] = {chunk_one_buffer, chunk_two_buffer, chunk_three_buffer}; 

  blosc2_init();
  blosc2_remove_urlpath(urlpath);

  // Note: the storage parameters are copied when passed into
  // blosc2_schunk_new(). Consequently, compcode and use_dict
  // settings cannot be changed after schunk creation.
  blosc2_cparams cparams = BLOSC2_CPARAMS_DEFAULTS;
  cparams.compcode = BLOSC_LZ4; // or BLOSC_LZ4HC
  cparams.use_dict = 1;
  cparams.typesize = 1;
  blosc2_dparams dparams = BLOSC2_DPARAMS_DEFAULTS;
  blosc2_storage storage = {
    .contiguous = true,
    .urlpath = (char *)urlpath,
    .cparams = &cparams,
    .dparams = &dparams,
  };

  schunk = blosc2_schunk_new(&storage);
  if (schunk == NULL) {
    fprintf(stderr, "failed to create schunk\n");
    goto cleanup;
  }

  int64_t nchunks;
  for (int chunk_id = 0; chunk_id < 3; chunk_id += 1) {
    char* chunk_buffer = chunk_buffers[chunk_id];

    int32_t chunk_payload_len = build_chunk_payload(chunk_buffer, PAYLOAD_CAP, chunk_id * 128);
    if (chunk_payload_len <= 0) {
      fprintf(stderr, "failed to build chunk payload\n");
      goto cleanup;
    }
    
    nchunks = blosc2_schunk_append_buffer(schunk, chunk_buffer, chunk_payload_len + 1);
    if (nchunks < 0) {
      fprintf(stderr, "failed to append chunk");
      goto cleanup;
    }
  }

  printf("After appending 3 chunks to the schunk...\n");
  int print_rc = print_and_validate_schunk(schunk, nchunks, chunk_buffers);
  if (print_rc < 0) {
    fprintf(stderr, "validation failed\n");
    goto cleanup;
  }

  int free_rc = blosc2_schunk_free(schunk);
  schunk = NULL;
  if (free_rc != 0) {
    fprintf(stderr, "failed to free schunk\n");
    goto cleanup;
  }

  schunk = blosc2_schunk_open(urlpath);
  if (schunk == NULL) {
    fprintf(stderr, "failed to reopen schunk\n");
    goto cleanup;
  }

  printf("\nAfter closing and reopening, the data (and LZ4 dict) should persist...\n");
  print_rc = print_and_validate_schunk(schunk, nchunks, chunk_buffers);
  if (print_rc < 0) {
    fprintf(stderr, "validation failed\n");
    goto cleanup;
  }

  rc = 0;

cleanup:
  if (schunk != NULL) {
    blosc2_schunk_free(schunk);
  }

  blosc2_remove_urlpath(urlpath);
  blosc2_destroy();

  return rc;
}
