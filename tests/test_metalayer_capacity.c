/*
  Copyright (c) 2026  Blosc Development Team <blosc@blosc.org>
  https://blosc.org
  License: BSD 3-Clause (see LICENSE.txt)

  See LICENSE.txt for details about copyright and rights to use.

  The metalayer arrays of a super-chunk are fixed-size, and so is the one in a
  b2nd context.  Appending past the last entry used to store the new pointer on
  top of the count that follows the array, after which the next access walked
  off the heap.  Adding one metalayer too many must be rejected instead.
*/

#include <stdio.h>

#include "b2nd.h"
#include "test_common.h"

int tests_run = 0;

static uint8_t content[4] = {1, 2, 3, 4};


static char* test_meta_add_capacity(void) {
  blosc2_storage storage = BLOSC2_STORAGE_DEFAULTS;
  blosc2_schunk *schunk = blosc2_schunk_new(&storage);
  mu_assert("Cannot create the super-chunk", schunk != NULL);
  for (int i = 0; i < BLOSC2_MAX_METALAYERS; ++i) {
    char name[16];
    snprintf(name, sizeof(name), "meta%d", i);
    mu_assert("Cannot add a metalayer", blosc2_meta_add(schunk, name, content, 4) == i);
  }
  mu_assert("A metalayer past the last entry must be rejected",
            blosc2_meta_add(schunk, "one too many", content, 4) < 0);
  mu_assert("The rejected metalayer must not be counted",
            schunk->nmetalayers == BLOSC2_MAX_METALAYERS);
  blosc2_schunk_free(schunk);
  return EXIT_SUCCESS;
}


static char* test_vlmeta_add_capacity(void) {
  blosc2_storage storage = BLOSC2_STORAGE_DEFAULTS;
  blosc2_schunk *schunk = blosc2_schunk_new(&storage);
  mu_assert("Cannot create the super-chunk", schunk != NULL);
  for (int i = 0; i < BLOSC2_MAX_VLMETALAYERS; ++i) {
    char name[16];
    snprintf(name, sizeof(name), "vlmeta%d", i);
    mu_assert("Cannot add a variable-length metalayer",
              blosc2_vlmeta_add(schunk, name, content, 4, NULL) == i);
  }
  mu_assert("A variable-length metalayer past the last entry must be rejected",
            blosc2_vlmeta_add(schunk, "one too many", content, 4, NULL) < 0);
  mu_assert("The rejected variable-length metalayer must not be counted",
            schunk->nvlmetalayers == BLOSC2_MAX_VLMETALAYERS);
  blosc2_schunk_free(schunk);
  return EXIT_SUCCESS;
}


static char* test_create_ctx_capacity(void) {
  int64_t shape[] = {16};
  int32_t chunkshape[] = {8};
  int32_t blockshape[] = {4};
  blosc2_metalayer metalayers[B2ND_MAX_METALAYERS + 1];
  char names[B2ND_MAX_METALAYERS + 1][16];
  for (int i = 0; i < B2ND_MAX_METALAYERS + 1; ++i) {
    snprintf(names[i], sizeof(names[i]), "meta%d", i);
    metalayers[i].name = names[i];
    metalayers[i].content = content;
    metalayers[i].content_len = 4;
  }
  b2nd_context_t *ctx = b2nd_create_ctx(NULL, 1, shape, chunkshape, blockshape, "|u1", 0,
                                        metalayers, B2ND_MAX_METALAYERS + 1);
  mu_assert("A context with more metalayers than it holds must be rejected", ctx == NULL);
  ctx = b2nd_create_ctx(NULL, 1, shape, chunkshape, blockshape, "|u1", 0,
                        metalayers, B2ND_MAX_METALAYERS);
  mu_assert("Cannot create a context with as many metalayers as it holds", ctx != NULL);
  b2nd_free_ctx(ctx);
  return EXIT_SUCCESS;
}


static char *all_tests(void) {
  mu_run_test(test_meta_add_capacity);
  mu_run_test(test_vlmeta_add_capacity);
  mu_run_test(test_create_ctx_capacity);
  return EXIT_SUCCESS;
}


int main(void) {
  char *result;

  blosc2_init();
  result = all_tests();
  blosc2_destroy();
  if (result != EXIT_SUCCESS) {
    printf(" (%s)\n", result);
  }
  else {
    printf(" ALL TESTS PASSED");
  }
  printf("\tTests run: %d\n", tests_run);

  return result != EXIT_SUCCESS;
}
