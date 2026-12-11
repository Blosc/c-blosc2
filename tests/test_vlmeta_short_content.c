/*
  Copyright (c) 2026  Blosc Development Team <blosc@blosc.org>
  https://blosc.org
  License: BSD 3-Clause (see LICENSE.txt)

  Regression test for an out-of-bounds read of the chunk header of a
  variable-length metalayer in schunk.c.  The content of a vlmetalayer is a
  Blosc2 chunk, but for a frame-backed super-chunk its length comes from the
  frame trailer and the buffer holding it is allocated with exactly that many
  bytes.  blosc2_vlmeta_get() handed that buffer to blosc2_cbuffer_sizes(),
  which reads a whole BLOSC_MIN_HEADER_LENGTH (16) byte header, so a frame
  declaring a shorter content read past the end of the allocation.
*/

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "test_common.h"

int tests_run = 0;

#define VLMETA_NAME "vlshortprobe"
#define VLMETA_PAYLOAD_LEN 64
#define NELEM 1000

/* msgpack markers used by the frame trailer (see frame_update_trailer()) */
#define MSGPACK_FIXARRAY4 (0x90 + 4)
#define MSGPACK_FIXARRAY3 (0x90 + 3)
#define MSGPACK_UINT16 0xcd
#define MSGPACK_MAP16 0xde
#define MSGPACK_FIXSTR 0xa0
#define MSGPACK_INT32 0xd2
#define MSGPACK_BIN32 0xc6

/* The name of the first vlmetalayer starts 10 bytes into the trailer */
#define TRAILER_FIRST_NAME 10

/* The trailer stores its integers big-endian */
static int32_t get_i32_be(const uint8_t *src) {
  return (int32_t)(((uint32_t)src[0] << 24) | ((uint32_t)src[1] << 16) |
                   ((uint32_t)src[2] << 8) | (uint32_t)src[3]);
}

static void put_i32_be(uint8_t *dst, int32_t value) {
  uint32_t uvalue = (uint32_t)value;
  dst[0] = (uint8_t)((uvalue >> 24) & 0xffu);
  dst[1] = (uint8_t)((uvalue >> 16) & 0xffu);
  dst[2] = (uint8_t)((uvalue >> 8) & 0xffu);
  dst[3] = (uint8_t)(uvalue & 0xffu);
}

/* Rewrite the declared length of the content of the only vlmetalayer of a cframe.
   The trailer carries a 4 element fixarray, the trailer version, a 3 element array,
   the size of the index, a map with one entry per vlmetalayer (its name plus the
   offset of its content from the start of the trailer) and then the contents, each
   introduced by a bin32 marker and its length.  Locating the name gives the start of
   the trailer, and from there the index entry gives the marker to patch.  Returns the
   previous length, or -1 when the entry cannot be found. */
static int32_t shorten_vlmeta_content(uint8_t *cframe, int64_t cframe_len,
                                      const char *name, int32_t new_len) {
  int64_t name_len = (int64_t)strlen(name);

  for (int64_t pos = TRAILER_FIRST_NAME; pos + name_len + 5 <= cframe_len; pos++) {
    uint8_t *trailer = cframe + pos - TRAILER_FIRST_NAME;
    if (cframe[pos - 1] != (uint8_t)(MSGPACK_FIXSTR + name_len) ||
        memcmp(cframe + pos, name, (size_t)name_len) != 0 ||
        cframe[pos + name_len] != MSGPACK_INT32) {
      continue;
    }
    /* The msgpack preamble of a trailer holding exactly one vlmetalayer */
    if (trailer[0] != MSGPACK_FIXARRAY4 || trailer[2] != MSGPACK_FIXARRAY3 ||
        trailer[3] != MSGPACK_UINT16 || trailer[6] != MSGPACK_MAP16 ||
        trailer[7] != 0 || trailer[8] != 1) {
      continue;
    }
    int32_t content_offset = get_i32_be(cframe + pos + name_len + 1);
    int64_t marker_pos = (pos - TRAILER_FIRST_NAME) + content_offset;
    if (content_offset <= 0 || marker_pos + 5 > cframe_len ||
        cframe[marker_pos] != MSGPACK_BIN32) {
      continue;
    }
    int32_t old_len = get_i32_be(cframe + marker_pos + 1);
    if (old_len < BLOSC_MIN_HEADER_LENGTH) {
      continue;
    }
    put_i32_be(cframe + marker_pos + 1, new_len);
    return old_len;
  }
  return -1;
}

/* Build a cframe with one data chunk and one vlmetalayer, and return a private copy
   of it.  The caller frees it. */
static uint8_t *make_cframe(int64_t *cframe_len) {
  int32_t data[NELEM];
  uint8_t payload[VLMETA_PAYLOAD_LEN];

  for (int i = 0; i < NELEM; i++) {
    data[i] = i;
  }
  memset(payload, 0x5a, sizeof(payload));

  blosc2_storage storage = BLOSC2_STORAGE_DEFAULTS;
  storage.contiguous = true;
  blosc2_schunk *schunk = blosc2_schunk_new(&storage);
  if (schunk == NULL) {
    return NULL;
  }
  if (blosc2_schunk_append_buffer(schunk, data, (int32_t)sizeof(data)) != 1 ||
      blosc2_vlmeta_add(schunk, VLMETA_NAME, payload, (int32_t)sizeof(payload), NULL) < 0) {
    blosc2_schunk_free(schunk);
    return NULL;
  }

  uint8_t *cframe = NULL;
  bool needs_free = false;
  int64_t len = blosc2_schunk_to_buffer(schunk, &cframe, &needs_free);
  uint8_t *copy = NULL;
  if (len > 0) {
    copy = malloc((size_t)len);
    if (copy != NULL) {
      memcpy(copy, cframe, (size_t)len);
      *cframe_len = len;
    }
  }
  if (needs_free) {
    free(cframe);
  }
  blosc2_schunk_free(schunk);
  return copy;
}

/* A frame that declares a vlmetalayer content shorter than a chunk header must be
   rejected instead of parsed.  The read it used to do is undefined behaviour, so it
   shows up as a heap-buffer-overflow under a sanitizer rather than a wrong result. */
static char *check_declared_len(int32_t declared_len) {
  int64_t cframe_len = 0;
  uint8_t *cframe = make_cframe(&cframe_len);
  mu_assert("cannot build the cframe", cframe != NULL);

  int32_t old_len = shorten_vlmeta_content(cframe, cframe_len, VLMETA_NAME, declared_len);
  if (old_len <= declared_len) {
    free(cframe);
    mu_assert("cannot find the vlmetalayer content in the trailer", false);
  }

  blosc2_schunk *schunk = blosc2_schunk_from_buffer(cframe, cframe_len, true);
  if (schunk == NULL) {
    free(cframe);
    mu_assert("cannot open the crafted frame", false);
  }

  uint8_t *content = NULL;
  int32_t content_len = -1;
  int rc = blosc2_vlmeta_get(schunk, VLMETA_NAME, &content, &content_len);
  blosc2_schunk_free(schunk);
  free(cframe);

  mu_assert("a vlmetalayer shorter than a chunk header was accepted", rc < 0);
  mu_assert("content was returned for a rejected vlmetalayer", content == NULL);

  return EXIT_SUCCESS;
}

static char *test_vlmeta_short_content(void) {
  blosc2_init();

  char *result = check_declared_len(0);
  if (result == EXIT_SUCCESS) {
    result = check_declared_len(4);
  }
  if (result == EXIT_SUCCESS) {
    result = check_declared_len(BLOSC_MIN_HEADER_LENGTH - 1);
  }

  blosc2_destroy();
  return result;
}

/* An untouched frame must still give its vlmetalayer back */
static char *test_vlmeta_roundtrip(void) {
  blosc2_init();

  int64_t cframe_len = 0;
  uint8_t *cframe = make_cframe(&cframe_len);
  mu_assert("cannot build the cframe", cframe != NULL);

  blosc2_schunk *schunk = blosc2_schunk_from_buffer(cframe, cframe_len, true);
  if (schunk == NULL) {
    free(cframe);
    mu_assert("cannot open the frame", false);
  }

  uint8_t *content = NULL;
  int32_t content_len = 0;
  int rc = blosc2_vlmeta_get(schunk, VLMETA_NAME, &content, &content_len);
  mu_assert("cannot read back the vlmetalayer", rc >= 0);
  mu_assert("wrong vlmetalayer length", content_len == VLMETA_PAYLOAD_LEN);
  for (int i = 0; i < VLMETA_PAYLOAD_LEN; i++) {
    mu_assert("wrong vlmetalayer content", content[i] == 0x5a);
  }

  free(content);
  blosc2_schunk_free(schunk);
  free(cframe);
  blosc2_destroy();

  return EXIT_SUCCESS;
}

static char *all_tests(void) {
  mu_run_test(test_vlmeta_roundtrip);
  mu_run_test(test_vlmeta_short_content);
  return EXIT_SUCCESS;
}

int main(void) {
  char *result;

  result = all_tests();
  if (result != EXIT_SUCCESS) {
    printf(" (%s)\n", result);
  }
  else {
    printf(" ALL TESTS PASSED");
  }
  printf("\tTests run: %d\n", tests_run);

  return result != EXIT_SUCCESS;
}
