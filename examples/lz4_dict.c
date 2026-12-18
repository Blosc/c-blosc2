/*
  Copyright (c) 2026  Blosc Development Team <blosc@blosc.org>
  https://blosc.org
  License: BSD 3-Clause (see LICENSE.txt)

  Example program showing use of Blosc2 with LZ4/LZ4HC
  dictionaries. Creates two schunks backed by LZ4HC, shows
  persistence, and compares compressed sizes with or without
  a dictionary.

  Input parameters can be easily changed to use the LZ4
  codec instead of LZ4HC.
*/

#include <inttypes.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "blosc2.h"

#define PAYLOAD_CAP 32768
#define RECORDS_PER_PAYLOAD 128

/*
 * The LZ4 README highlights dictionary compression as most
 * beneficial for small files. This example uses 1 KiB blocks
 * so that repeated JSON fields reappear in several blocks.
 * The dictionary then makes those patterns available to each
 * block during compression.
 */
#define BLOCKSIZE 1024

/*
 * Builds a char payload, representing patterned JSON records,
 * to be compressed into chunks. With the LZ4HC codec in use,
 * this will also be sampled for the codec dictionary.

 * Note that payloads used with LZ4/LZ4HC:
 * 1. To be useful for the codec, should contain patterns
 *    repeated throughout the chunk.
 * 2. Must be >=5120 bytes, otherwise Blosc2 will fall back to
 *    ordinary compression. (Blosc2 caps the dictionary at
 *    5% of the payload size, and falls back if that cap is
 *    below BLOSC2_MINUSEFULDICT=256 bytes).
 */
int32_t build_chunk_payload(char* payload, size_t payload_cap, int start_id) {
  int32_t payload_len = 0;
  for (int i = 0; i < RECORDS_PER_PAYLOAD; ++i) {
    int user_id = i + start_id;
    int written = snprintf(
        payload + payload_len, payload_cap - (size_t)payload_len,
        "{\"user_id\":\"%03d\",\"vegetarian\":\"%s\",\"vegan\":\"%s\","
        "\"message\":\"Profile update received from account settings; "
        "dietary preferences were saved.\"}\n",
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

int64_t append_chunks(blosc2_schunk* schunk, char** chunk_buffers, int nchunks_to_add) {
  int64_t nchunks = 0;

  for (int chunk_id = 0; chunk_id < nchunks_to_add; chunk_id += 1) {
    char* chunk_buffer = chunk_buffers[chunk_id];

    int32_t chunk_payload_len = build_chunk_payload(chunk_buffer, PAYLOAD_CAP, chunk_id * RECORDS_PER_PAYLOAD);
    if (chunk_payload_len <= 0) {
      fprintf(stderr, "failed to build chunk payload\n");
      return -1;
    }
    
    nchunks = blosc2_schunk_append_buffer(schunk, chunk_buffer, chunk_payload_len + 1);
    if (nchunks < 0) {
      fprintf(stderr, "failed to append chunk\n");
      return -1;
    }
  }

  return nchunks;
}

/* 
 * Use the public blosc2_schunk_get_cparams() API to inspect
 * the schunk's current compression settings, including after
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

int print_and_validate_schunk(blosc2_schunk* schunk, size_t nchunks, char* expected_results[], int expected_use_dict) {
  int use_dict = get_use_dict(schunk);
  if (use_dict != expected_use_dict) {
    fprintf(stderr, "unexpected value for use_dict=%d\n", use_dict);
    return -1;
  }

  printf("  use_dict: %5d (<- dictionary boolean)\n", use_dict);
  printf("  cbytes:   %5" PRIi64 " (<- sum of each chunk's compressed bytes)\n", schunk->cbytes);
  printf("  nbytes:   %5" PRIi64 " (<- sum of each chunk's uncompressed bytes)\n", schunk->nbytes);

  int rc = 0;
  for (size_t i = 0; i < nchunks; i++) {
    const char* expected_result = expected_results[i];
    rc = print_and_validate_chunk(schunk, (int)i, expected_result);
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
  blosc2_schunk *schunk_no_dict = NULL;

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
  cparams.compcode = BLOSC_LZ4HC; // or BLOSC_LZ4
  cparams.blocksize = BLOCKSIZE; 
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

  int64_t nchunks = append_chunks(schunk, chunk_buffers, 3);
  if (nchunks < 0) {
    fprintf(stderr, "failed to append chunks\n");
    goto cleanup;
  }

  printf("After appending chunks to the schunk...\n");
  int print_rc = print_and_validate_schunk(schunk, (size_t)nchunks, chunk_buffers, 1);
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
  print_rc = print_and_validate_schunk(schunk, (size_t)nchunks, chunk_buffers, 1);
  if (print_rc < 0) {
    fprintf(stderr, "validation failed\n");
    goto cleanup;
  }

  blosc2_cparams cparams_no_dict = BLOSC2_CPARAMS_DEFAULTS;
  cparams_no_dict.compcode = BLOSC_LZ4HC; // or BLOSC_LZ4
  cparams_no_dict.use_dict = 0;         // <- Different!
  cparams_no_dict.typesize = 1;
  cparams_no_dict.blocksize = BLOCKSIZE; 
  blosc2_storage storage_no_dict = {
    .cparams = &cparams_no_dict,
    .dparams = &dparams,                // reuse dparams
  };

  schunk_no_dict = blosc2_schunk_new(&storage_no_dict);
  if (schunk_no_dict == NULL) {
    fprintf(stderr, "failed to create schunk\n");
    goto cleanup;
  }

  nchunks = append_chunks(schunk_no_dict, chunk_buffers, 3);
  if (nchunks < 0) {
    fprintf(stderr, "failed to append chunks\n");
    goto cleanup;
  }

  // Dictionary savings depend on the input data.
  // Consider whether the data contains patterns often
  // enough for the savings to exceed dict storage cost.
  // 
  // On the author's machine, including a dict here
  // reduces compressed size from 10,591 -> 5,920 bytes.
  printf("\nAfter appending the same chunks without a dictionary...\n");
  print_rc = print_and_validate_schunk(schunk_no_dict, (size_t)nchunks, chunk_buffers, 0);
  if (print_rc < 0) {
    fprintf(stderr, "validation failed\n");
    goto cleanup;
  }

  rc = 0;

cleanup:
  if (schunk != NULL) {
    blosc2_schunk_free(schunk);
  }
  if (schunk_no_dict != NULL) {
    blosc2_schunk_free(schunk_no_dict);
  }

  blosc2_remove_urlpath(urlpath);
  blosc2_destroy();

  return rc;
}
