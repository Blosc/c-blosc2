/* Blizz levels, stream formats and malformed payloads. BSD 3-Clause. */
#include "blosc2.h"
#include "blizz.h"
#include "blosclz.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "Failed at line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

enum { N = 262147 };
static uint8_t input[N], output[N], buf[N + BLOSC2_MAX_OVERHEAD];

static uint8_t random_byte(void) {
  static uint32_t seed = 1234;
  seed = seed * 1664525u + 1013904223u;
  return (uint8_t)(seed >> 24);
}

static blosc2_cparams params(int level, int ts) {
  blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
  cp.compcode = BLOSC_BLIZZ;
  cp.clevel = level;
  cp.typesize = ts;
  memset(cp.filters, 0, sizeof(cp.filters));
  return cp;
}

static int32_t load32(const uint8_t* p) {
  return (int32_t)(p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24);
}

static void store32(uint8_t* p, int32_t v) {
  p[0] = (uint8_t)v;
  p[1] = (uint8_t)(v >> 8);
  p[2] = (uint8_t)(v >> 16);
  p[3] = (uint8_t)((uint32_t)v >> 24);
}

static void check_public_codec(void) {
  const char* name;
  CHECK(BLOSC_BLIZZ == 6 && blosc2_compcode_to_compname(6, &name) == 6);
  CHECK(!strcmp(name, "blizz") && blosc2_compname_to_compcode(name) == 6);
  CHECK(strstr(blosc2_list_compressors(), ",blizz"));
  char *library, *version;
  CHECK(blosc2_get_complib_info(name, &library, &version) == BLOSC_BLIZZ_LIB);
  CHECK(!strcmp(library, "Blizz") && !strcmp(version, BLIZZ_VERSION_STRING));
  free(library);
  free(version);
  CHECK(blosc2_get_complib_info("blosclz", &library, &version) == BLOSC_BLOSCLZ_LIB);
  CHECK(!strcmp(library, "BloscLZ") && !strcmp(version, BLOSCLZ_VERSION_STRING));
  free(library);
  free(version);
  CHECK(blosc2_get_complib_info("nf12", &library, &version) == -1);
  CHECK(library == NULL && version == NULL);

  enum { SIZE = 65536 };
  for (int i = 0; i < SIZE; ++i) input[i] = (uint8_t)(i / 32);
  CHECK(blosc1_set_compressor(name) == BLOSC_BLIZZ);
  int n = blosc2_compress(9, BLOSC_NOSHUFFLE, 4, input, SIZE, buf, sizeof(buf));
  CHECK(n > 0 && n < SIZE && (buf[BLOSC2_CHUNK_FLAGS] >> 5) == 5);
  CHECK(buf[BLOSC2_CHUNK_VERSIONLZ] == BLOSC_BLIZZ_VERSION_FORMAT);
  CHECK(!strcmp(blosc2_cbuffer_complib(buf), "Blizz"));
  CHECK(blosc1_set_compressor("blosclz") == BLOSC_BLOSCLZ);
  CHECK(blosc2_decompress(buf, n, output, SIZE) == SIZE && !memcmp(input, output, SIZE));

  buf[BLOSC2_CHUNK_VERSIONLZ]++;
  CHECK(blosc2_decompress(buf, n, output, SIZE) == BLOSC2_ERROR_VERSION_SUPPORT);
  buf[BLOSC2_CHUNK_VERSIONLZ] = BLOSC_BLIZZ_VERSION_FORMAT;

  // Blizz requires the extended header; reject Blosc1 headers on decompress and getitem.
  static uint8_t blosc1[SIZE + BLOSC_MIN_HEADER_LENGTH];
  int32_t diff = BLOSC_EXTENDED_HEADER_LENGTH - BLOSC_MIN_HEADER_LENGTH;
  int32_t blocksize = load32(buf + BLOSC2_CHUNK_BLOCKSIZE);
  int32_t nblocks = (SIZE + blocksize - 1) / blocksize;
  memcpy(blosc1, buf, BLOSC_MIN_HEADER_LENGTH);
  blosc1[BLOSC2_CHUNK_FLAGS] &= (uint8_t)~(BLOSC_DOSHUFFLE | BLOSC_DOBITSHUFFLE);
  store32(blosc1 + BLOSC2_CHUNK_CBYTES, n - diff);
  memcpy(blosc1 + BLOSC_MIN_HEADER_LENGTH, buf + BLOSC_EXTENDED_HEADER_LENGTH,
         (size_t)(n - BLOSC_EXTENDED_HEADER_LENGTH));
  for (int32_t j = 0; j < nblocks; ++j) {
    uint8_t* bp = blosc1 + BLOSC_MIN_HEADER_LENGTH + 4 * j;
    store32(bp, load32(bp) - diff);
  }
  CHECK(blosc2_decompress(blosc1, n - diff, output, SIZE) == BLOSC2_ERROR_INVALID_HEADER);
  CHECK(blosc2_getitem(blosc1, n - diff, 0, 4, output, 16) == BLOSC2_ERROR_INVALID_HEADER);

  memcpy(blosc1, buf, BLOSC_MIN_HEADER_LENGTH);
  blosc1[BLOSC2_CHUNK_FLAGS] = (uint8_t)((BLOSC_BLIZZ_FORMAT << 5) | BLOSC_MEMCPYED);
  store32(blosc1 + BLOSC2_CHUNK_CBYTES, BLOSC_MIN_HEADER_LENGTH + SIZE);
  memcpy(blosc1 + BLOSC_MIN_HEADER_LENGTH, input, SIZE);
  CHECK(blosc2_decompress(blosc1, BLOSC_MIN_HEADER_LENGTH + SIZE, output, SIZE) ==
        BLOSC2_ERROR_INVALID_HEADER);

  // Frames use 6 as the escape for the full codec ID.
  blosc2_cparams cp = params(9, 4);
  blosc2_storage storage = BLOSC2_STORAGE_DEFAULTS;
  storage.cparams = &cp;
  storage.contiguous = true;
  blosc2_schunk* sc = blosc2_schunk_new(&storage);
  CHECK(sc && blosc2_schunk_append_buffer(sc, input, SIZE) == 1);
  uint8_t* frame;
  bool needs_free;
  int64_t len = blosc2_schunk_to_buffer(sc, &frame, &needs_free);
  CHECK(len > 0);
  blosc2_schunk* copy = blosc2_schunk_from_buffer(frame, len, true);
  CHECK(copy && copy->compcode == BLOSC_BLIZZ && copy->clevel == 9);
  memset(output, 0, SIZE);
  CHECK(blosc2_schunk_decompress_chunk(copy, 0, output, SIZE) == SIZE && !memcmp(input, output, SIZE));
  blosc2_schunk_free(copy);
  if (needs_free) free(frame);
  blosc2_schunk_free(sc);
}

static int copy_prefilter(blosc2_prefilter_params* p) {
  memcpy(p->output, p->input, p->output_size);
  return 0;
}

static int copy_postfilter(blosc2_postfilter_params* params) {
  memcpy(params->output, params->input, params->size);
  return 0;
}

static int check_untouched_postfilter(blosc2_postfilter_params* params) {
  const uint8_t* expected = (const uint8_t*)params->user_data + params->offset;
  if (memcmp(params->input, expected, (size_t)params->size) != 0) {
    return 1;
  }
  for (int32_t i = 0; i < params->size; ++i) {
    if (params->output[i] != 0xa5) {
      return 1;
    }
  }
  return 0;
}

static void check_auto_shuffle(void) {
  enum { B = 32768, N = 4 * B };
  static uint8_t input[N], output[N], buf[N + BLOSC2_MAX_OVERHEAD];
  uint32_t rnd = 1234;
  for (int i = 0; i < B; ++i) {
    input[i] = (uint8_t)(i % 2 ? 17 : i / 2);
    input[B + i] = (uint8_t)(i % 2 ? 23 : (i / 2) % 8);
    rnd = rnd * 1664525u + 1013904223u;
    input[2 * B + i] = (uint8_t)(rnd >> 24);
    input[3 * B + i] = 37;
  }
  blosc2_cparams cp = params(5, 2);
  cp.blocksize = B;
  cp.nthreads = 4;
  blosc2_context* cc = blosc2_create_cctx(cp);
  blosc2_context* dc = blosc2_create_dctx(BLOSC2_DPARAMS_DEFAULTS);
  CHECK(cc && dc);
  int n = blosc2_compress_ctx(cc, input, N, buf, sizeof(buf));
  CHECK(n > 0 && n < N && (buf[BLOSC2_CHUNK_FLAGS] & 0x10));
  int off[4];
  for (int j = 0; j < 4; ++j) {
    off[j] = load32(buf + BLOSC_EXTENDED_HEADER_LENGTH + 4 * j);
    CHECK(off[j] > 0 && off[j] < n - 4);
  }
  CHECK((buf[off[0] + 4] & 7) == (BLOSC_SHUFFLE | 4));
  CHECK((buf[off[1] + 4] & 7) == BLOSC_BITSHUFFLE);
  CHECK(load32(buf + off[2]) == B && load32(buf + off[3]) == -37);
  CHECK(blosc2_decompress_ctx(dc, buf, n, output, N) == N && !memcmp(input, output, N));
  for (int j = 1; j <= 3; ++j) {
    CHECK(blosc2_getitem_ctx(dc, buf, n, j * B / 2 - 3, 10, output, 20) == 20);
    CHECK(!memcmp(input + j * B - 6, output, 20));
  }
  buf[off[1] + 4] |= 3;
  CHECK(blosc2_decompress_ctx(dc, buf, n, output, N) < 0);
  blosc2_free_ctx(dc);
  blosc2_free_ctx(cc);

  // The secondary decoder and postfilter both need scratch during this round trip.
  // Vary the step every 16 elements so the encoded matches repeat enough for LZ4.
  for (int i = 0; i < B / 2; ++i) {
    int step = i / 16;
    input[2 * i] = (uint8_t)(step * (step + 1) / 2);
  }
  cp.second_codec = BLOSC2_SECOND_CODEC_LZ4;
  blosc2_dparams dp = BLOSC2_DPARAMS_DEFAULTS;
  blosc2_postfilter_params postparams = {0};
  dp.postfilter = copy_postfilter;
  dp.postparams = &postparams;
  // L4 guarantees an LZ payload. At L5 a sparse result can make the
  // second codec unnecessary. Both cases must survive the postfilter
  // without touching dest before the postfilter runs.
  for (int level = 4; level <= 5; ++level) {
    cp.clevel = level;
    dp.nthreads = 1;
    dp.postfilter = copy_postfilter;
    postparams.user_data = NULL;
    cc = blosc2_create_cctx(cp);
    dc = blosc2_create_dctx(dp);
    CHECK(cc && dc);
    n = blosc2_compress_ctx(cc, input, 2 * B, buf, sizeof(buf));
    CHECK(n > 0 && n < 2 * B);
    if (level == 4) CHECK(buf[BLOSC2_CHUNK_BLOSC2_FLAGS2] & BLOSC2_SECONDARY_MASK);
    memset(output, 0, 2 * B);
    CHECK(blosc2_decompress_ctx(dc, buf, n, output, 2 * B) == 2 * B && !memcmp(input, output, 2 * B));
    blosc2_free_ctx(dc);

    // Decompressing with a postfilter must not touch dest before the postfilter runs.
    postparams.user_data = input;
    dp.postfilter = check_untouched_postfilter;
    for (int16_t threads = 1; threads <= 2; ++threads) {
      dp.nthreads = threads;
      dc = blosc2_create_dctx(dp);
      CHECK(dc);
      memset(output, 0xa5, 2 * B);
      CHECK(blosc2_decompress_ctx(dc, buf, n, output, 2 * B) == 2 * B);
      for (int i = 0; i < 2 * B; ++i) CHECK(output[i] == 0xa5);
      blosc2_free_ctx(dc);
    }
    dp.nthreads = 1;
    dc = blosc2_create_dctx(dp);
    CHECK(dc);
    memset(output, 0xa5, B);
    CHECK(blosc2_getitem_ctx(dc, buf, n, 0, B / 2, output, B) == B);
    for (int i = 0; i < B; ++i) CHECK(output[i] == 0xa5);
    blosc2_free_ctx(dc);
    blosc2_free_ctx(cc);
  }
}

static void check_repetitive_planes(void) {
  enum { N = 32768 };
  static uint8_t input[N], output[N], buf[N + BLOSC2_MAX_OVERHEAD];
  for (int i = 0; i < N / 4; ++i) {
    // Two fully varying planes, five changes in the first 63 pairs, and padding.
    input[4*i] = input[4*i + 1] = (uint8_t)(i % 2 ? 255 : 0);
    input[4*i + 2] = (uint8_t)(i / 12);
  }
  CHECK(blizz_choose_shuffle(input, N, 4, 3) == BLOSC_SHUFFLE);
  CHECK(blizz_choose_shuffle(input, N, 4, 4) == BLOSC_SHUFFLE);

  // The constant padding byte favors ByteDelta at both levels.
  for (int level = 3; level <= 4; ++level) {
    blosc2_cparams cp = params(level, 4);
    cp.blocksize = N;
    blosc2_context* cc = blosc2_create_cctx(cp);
    blosc2_context* dc = blosc2_create_dctx(BLOSC2_DPARAMS_DEFAULTS);
    CHECK(cc && dc);
    int n = blosc2_compress_ctx(cc, input, N, buf, sizeof(buf));
    CHECK(n > 0 && n < N);
    int off = load32(buf + BLOSC_EXTENDED_HEADER_LENGTH);
    CHECK(off > 0 && off < n - 4);
    CHECK((buf[off + 4] & 7) == (BLOSC_SHUFFLE | 4));
    CHECK(blosc2_decompress_ctx(dc, buf, n, output, N) == N && !memcmp(input, output, N));
    blosc2_free_ctx(dc);
    blosc2_free_ctx(cc);
  }

  // With two slow-changing planes and no constant padding, only L1 and L2
  // favor ByteDelta. Restore the padding before testing the sixth change.
  for (int i = 0; i < 64; ++i) input[4*i + 3] = (uint8_t)(i / 12);
  CHECK(blizz_choose_shuffle(input, N, 4, 2) == BLOSC_SHUFFLE);
  CHECK(blizz_choose_shuffle(input, N, 4, 3) == BLOSC_BITSHUFFLE);
  for (int i = 0; i < 64; ++i) input[4*i + 3] = 0;

  // A sixth change drops the plane below the 58-pair cutoff.
  input[4*63 + 2]++;
  CHECK(blizz_choose_shuffle(input, N, 4, 3) == BLOSC_BITSHUFFLE);
  input[4*63 + 2]--;
  for (int i = 0; i < 64; ++i) input[4*i + 1] = 0;
  CHECK(blizz_choose_shuffle(input, N, 4, 9) == BLOSC_SHUFFLE);
  // Three repetitive planes must not hide unused bits in a changing low byte.
  for (int i = 0; i < 64; ++i) input[4*i] &= 0x0f;
  CHECK(blizz_choose_shuffle(input, N, 4, 1) == BLOSC_BITSHUFFLE);
}

static void check_bitshuffle_preview(int ts) {
  enum { B = 128 * 1024, N = 3 * B };
  static uint8_t input[N], output[N], buf[N + BLOSC2_MAX_OVERHEAD];
  uint32_t rnd = 1234;
  for (int i = 0; i < N; ++i) {
    rnd = rnd * 1664525u + 1013904223u;
    input[i] = (uint8_t)(rnd >> 24);
  }
  // Stable interior bits favor bitshuffle. Make only the second block's
  // head and the third block's tail compressible after a short noisy edge.
  for (int i = 0; i < N; i += ts) input[i + 1] &= 0x8f;
  for (int i = 0; i < B; i += ts) {
    input[B + i] &= 0xfe;
    input[2 * B + i + ts - 1] &= 0x7f;
  }
  for (int i = 0; i < 16; i += 2) {
    input[B + i * ts] |= 1;
    input[N - 1 - i * ts] |= 0x80;
  }
  for (int i = 0; i < 3; ++i) {
    for (int level = 1; level <= 8; ++level) {
      CHECK(blizz_choose_shuffle(input + i * B, B, ts, level) == BLOSC_BITSHUFFLE);
      CHECK(blizz_skip_bitshuffle(input + i * B, B, ts, level, output) == (i == 0));
    }
  }
  CHECK(!blizz_skip_bitshuffle(input, B, ts, 9, output));
  CHECK(!blizz_skip_bitshuffle(input, B - 1, ts, 5, output));
  CHECK(!blizz_skip_bitshuffle(input, 8192, ts, 5, output));

  blosc2_cparams cp = params(3, ts);
  cp.blocksize = B;
  cp.nthreads = 3;
  blosc2_context* cc = blosc2_create_cctx(cp);
  blosc2_context* dc = blosc2_create_dctx(BLOSC2_DPARAMS_DEFAULTS);
  CHECK(cc && dc);
  int n = blosc2_compress_ctx(cc, input, N, buf, sizeof(buf));
  CHECK(n > 0 && n < N);
  for (int i = 0; i < 3; ++i) {
    int off = load32(buf + BLOSC_EXTENDED_HEADER_LENGTH + i * 4);
    CHECK(off > 0 && off < n - 4);
    int stored = load32(buf + off);
    CHECK(i == 0 ? stored == B : (stored > 1 && stored < B));
  }
  CHECK(blosc2_decompress_ctx(dc, buf, n, output, N) == N && !memcmp(input, output, N));
  CHECK(blosc2_getitem_ctx(dc, buf, n, B / ts - 1, 2, output, 2 * ts) == 2 * ts);
  CHECK(!memcmp(input + B - ts, output, 2 * ts));
  blosc2_free_ctx(dc);
  blosc2_free_ctx(cc);
}

// Random outer bits alone cannot tell whether the interior is structured.
static void check_direct_planes(void) {
  enum { SIZE = 128 * 1024 };
  for (int counter = 0; counter <= 1; ++counter) {
    uint32_t rnd = 123;
    for (int i = 0; i < SIZE; i += 2) {
      rnd = rnd * 1664525u + 1013904223u;
      input[i] = counter ? (uint8_t)((i & 254) | (rnd >> 31)) : (uint8_t)(rnd >> 24);
      rnd = rnd * 1664525u + 1013904223u;
      input[i + 1] = (uint8_t)((rnd >> 24) & 0x87);
    }
    CHECK(blizz_skip_bitshuffle(input, SIZE, 2, 1, output));
    for (int level = 4; level <= 9; ++level) {
      blosc2_cparams cp = params(level, 2);
      cp.blocksize = SIZE;
      blosc2_context* cc = blosc2_create_cctx(cp);
      CHECK(cc);
      int n = blosc2_compress_ctx(cc, input, SIZE, buf, sizeof(buf));
      CHECK(n > 0 && n < SIZE);
      int mode = buf[BLOSC_EXTENDED_HEADER_LENGTH + 8] >> 3;
      CHECK(mode == (counter || level < 6 ? BLIZZ_EXTENDED_LZ : BLIZZ_PLANES));
      CHECK(blosc2_compress_ctx(cc, input, SIZE, buf, n) == n);
      CHECK(blosc2_decompress(buf, n, output, SIZE) == SIZE && !memcmp(input, output, SIZE));
      CHECK(blosc2_compress_ctx(cc, input, SIZE, buf, 64) <= 0);
      blosc2_free_ctx(cc);
    }
  }
}

static void check_nf12_blocks(void) {
  enum { B = 32768, SIZE = 3 * B };
  // Padded weights with an outlier, a counter, and identical rows of weights.
  uint32_t seed = 42;
  for (int i = 0; i < B; i += 2) {
    seed = 1664525u * seed + 1013904223u;
    input[i] = (uint8_t)(seed >> 16);
    input[i + 1] = 0x3c | ((seed >> 24) & 0x83);
    input[B + i] = (uint8_t)(i / 2);
    input[B + i + 1] = (uint8_t)(i >> 9);
  }
  for (int i = 0; i < B; i += 512) memcpy(input + 2 * B + i, input, 512);
  memset(input, 0, 128);
  input[B / 2 + 1] = 0;
  blosc2_context* dc = blosc2_create_dctx(BLOSC2_DPARAMS_DEFAULTS);
  CHECK(dc);
  for (int level = 1; level <= 9; ++level) {
    blosc2_cparams cp = params(level, 2);
    cp.blocksize = B;
    cp.nthreads = 2;
    blosc2_context* cc = blosc2_create_cctx(cp);
    CHECK(cc);
    int n = blosc2_compress_ctx(cc, input, SIZE, buf, sizeof(buf));
    CHECK(n > 0 && n < SIZE);
    int first = load32(buf + BLOSC_EXTENDED_HEADER_LENGTH);
    int second = load32(buf + BLOSC_EXTENDED_HEADER_LENGTH + 4);
    int third = load32(buf + BLOSC_EXTENDED_HEADER_LENGTH + 8);
    CHECK(first > 0 && first < n - 5 && second > 0 && second < n - 5);
    CHECK((buf[first + 4] == BLIZZ_NF12_TAG) == (level <= 5));
    CHECK(buf[second + 4] != BLIZZ_NF12_TAG);
    CHECK(third > 0 && third < n - 5 && buf[third + 4] != BLIZZ_NF12_TAG);
    CHECK(blosc2_decompress_ctx(dc, buf, n, output, SIZE) == SIZE && !memcmp(input, output, SIZE));
    CHECK(blosc2_getitem_ctx(dc, buf, n, B / 2 - 1, 2, output, 4) == 4);
    CHECK(!memcmp(input + B - 2, output, 4));
    if (level <= 5) {
      buf[first + 4] |= BLOSC_SHUFFLE;
      CHECK(blosc2_decompress_ctx(dc, buf, n, output, SIZE) < 0);
      buf[first + 4] = BLIZZ_NF12_TAG;
      buf[first + 5] = 0;
      CHECK(blosc2_decompress_ctx(dc, buf, n, output, SIZE) < 0);
    }
    blosc2_free_ctx(cc);
  }
  blosc2_free_ctx(dc);
}

static void check_auto_blocksize(int level, int threads, int expected_kib) {
  enum { N = 1024 * 1024 };
  static uint8_t input[N] = {1}, buf[N + BLOSC2_MAX_OVERHEAD];
  blosc2_cparams cp = params(level, 8);
  cp.nthreads = threads;
  blosc2_context* cc = blosc2_create_cctx(cp);
  CHECK(cc);
  CHECK(blosc2_compress_ctx(cc, input, 32768, buf, sizeof(buf)) > 0);
  CHECK(blosc2_compress_ctx(cc, input, N, buf, sizeof(buf)) > 0);
  CHECK(load32(buf + BLOSC2_CHUNK_BLOCKSIZE) == expected_kib * 1024);
  blosc2_free_ctx(cc);
}

static void check_levels(int ts, int threads) {
  blosc2_dparams dp = BLOSC2_DPARAMS_DEFAULTS;
  dp.nthreads = threads;
  blosc2_context* dc = blosc2_create_dctx(dp);
  CHECK(dc);
  for (int level = 0; level <= 9; ++level) {
    blosc2_cparams cp = params(level, ts);
    cp.blocksize = 32768 / ts * ts;
    cp.nthreads = threads;
    blosc2_context* cc = blosc2_create_cctx(cp);
    CHECK(cc);
    for (int pass = 0; pass < 2; ++pass) {
      for (int i = 0; i < N; ++i) {
        input[i] = pass || (ts > 1 && i % ts == 0) ? random_byte() : (uint8_t)(i / 80);
      }
      int n = blosc2_compress_ctx(cc, input, N, buf, sizeof(buf));
      CHECK(n > 0 && n <= (int)sizeof(buf));
      CHECK(blosc2_decompress_ctx(dc, buf, n, output, N) == N && !memcmp(input, output, N));
      int start = cp.blocksize / ts - 3;
      CHECK(blosc2_getitem_ctx(dc, buf, n, start, 17, output, 17 * ts) == 17 * ts);
      CHECK(!memcmp(input + start * ts, output, 17 * ts));
      CHECK(blosc2_compress_ctx(cc, input, N, buf, 64) <= 0);
    }
    blosc2_free_ctx(cc);
  }
  blosc2_free_ctx(dc);
}

static void check_tag(int level, int mode) {
  enum { SIZE = 32768 };
  for (int i = 0; i < SIZE; ++i) {
    switch (mode) {
      case BLIZZ_PALETTE: input[i] = (uint8_t)((random_byte() & 15) * 17); break;
      case BLIZZ_SPARSE: input[i] = random_byte() < 12 ? (random_byte() | 1) : 0; break;
      case BLIZZ_PLANES: input[i] = (uint8_t)((random_byte() & 63) * 197); break;
      default: input[i] = i % 2 ? 0x55 : 0xaa;  // Alternating complements select unfiltered LZ.
    }
  }
  blosc2_cparams cp = params(level, 1);
  blosc2_context* cc = blosc2_create_cctx(cp);
  blosc2_context* dc = blosc2_create_dctx(BLOSC2_DPARAMS_DEFAULTS);
  CHECK(cc && dc);
  int n = blosc2_compress_ctx(cc, input, SIZE, buf, SIZE + BLOSC2_MAX_OVERHEAD);
  CHECK(n > 0 && n < SIZE && (buf[BLOSC2_CHUNK_FLAGS] & 0x10));
  CHECK(blosc2_decompress_ctx(dc, buf, n, output, SIZE) == SIZE && !memcmp(input, output, SIZE));
  // One block offset and one stream length precede this tag.
  uint8_t* tag = buf + BLOSC_EXTENDED_HEADER_LENGTH + 8;
  CHECK((*tag >> 3) == mode);
  if (mode == BLIZZ_EXTENDED_LZ) CHECK(*tag == 0);
  if (mode == BLIZZ_PLANES) {
    // Exercise all four quarter-length remainders and the exact output budget for a single plane.
    for (int size = SIZE - 3; size <= SIZE; ++size) {
      n = blosc2_compress_ctx(cc, input, size, buf, size + BLOSC2_MAX_OVERHEAD);
      CHECK(n > 0 && n < size && (*tag >> 3) == BLIZZ_PLANES);
      CHECK(blosc2_compress_ctx(cc, input, size, buf, n - 1) <= 0);
      CHECK(blosc2_compress_ctx(cc, input, size, buf, n) == n);
      CHECK(blosc2_decompress_ctx(dc, buf, n, output, size) == size && !memcmp(input, output, size));
    }
    CHECK(tag[1] == 4);  // Huffman
    tag[6] = 3;  // Three one-bit codes cannot fit.
    CHECK(blosc2_decompress_ctx(dc, buf, n, output, SIZE) < 0);
    tag[1] = 255;
    CHECK(blosc2_decompress_ctx(dc, buf, n, output, SIZE) < 0);
  }
  // Invalid layouts, reserved encodings and reserved high bits.
  const uint8_t bad[] = {3, 6, 5 << 3, 6 << 3, 7 << 3, 0x40, 0x80};
  for (size_t i = 0; i < sizeof(bad); ++i) {
    *tag = bad[i];
    CHECK(blosc2_decompress_ctx(dc, buf, n, output, SIZE) < 0);
  }
  blosc2_free_ctx(dc);
  blosc2_free_ctx(cc);
}

static void check_sparse_blocks(void) {
  // Isolated values favor plain shuffle. Repeated labels favor ByteDelta.
  enum { SIZE = 65532 };
  for (int delta = 0; delta <= 1; ++delta) {
    uint8_t label[4];
    for (int i = 0; i < SIZE; i += 4) {
      for (int j = 0; j < 4; ++j) {
        if (i % 128 == 0) label[j] = random_byte() | 1;
        input[i + j] = delta ? label[j] : (i % 188 == 0 ? random_byte() : 0);
      }
    }
    input[SIZE - 1] = 23;  // Exercise the scalar tail of the nonzero scan.
    for (int level = 5; level <= 9; ++level) {
      blosc2_cparams cp = params(level, 4);
      cp.blocksize = SIZE;
      blosc2_context* cc = blosc2_create_cctx(cp);
      CHECK(cc);
      int n = blosc2_compress_ctx(cc, input, SIZE, buf, sizeof(buf));
      CHECK(n > 0 && n < SIZE);
      int mode = BLIZZ_SEPARATED;
      CHECK(buf[BLOSC_EXTENDED_HEADER_LENGTH + 8] ==
            ((mode << 3) | BLOSC_SHUFFLE | (delta << 2)));
      CHECK(blosc2_compress_ctx(cc, input, SIZE, buf, n) == n);
      CHECK(blosc2_decompress(buf, n, output, SIZE) == SIZE && !memcmp(input, output, SIZE));
      blosc2_free_ctx(cc);
    }
  }
}

static void check_separated_bytes(void) {
  enum { SIZE = 65536 };
  for (int delta = 0; delta <= 1; ++delta) {
    for (int i = 0; i < SIZE; ++i) {
      input[i] = delta ? (uint8_t)(i / 48) : (i % 32 != 1 ? 0 : (random_byte() | 1));
    }
    for (int level = 5; level <= 9; ++level) {
      blosc2_cparams cp = params(level, 1);
      cp.blocksize = SIZE;
      blosc2_context* cc = blosc2_create_cctx(cp);
      CHECK(cc);
      int n = blosc2_compress_ctx(cc, input, SIZE, buf, sizeof(buf));
      CHECK(n > 0 && n < SIZE);
      CHECK(buf[BLOSC_EXTENDED_HEADER_LENGTH + 8] == ((BLIZZ_SEPARATED << 3) | (delta << 2)));
      CHECK(blosc2_compress_ctx(cc, input, SIZE, buf, n) == n);
      CHECK(blosc2_decompress(buf, n, output, SIZE) == SIZE && !memcmp(input, output, SIZE));
      blosc2_free_ctx(cc);
    }
  }
}

static void check_separated_payload(void) {
  // Raw gaps, one continuation and 129 compressed values. Exercise both
  // four-value groups and the scalar tail, including an exact final position.
  enum { VALUES = 129, GAPS = VALUES + 1, SIZE = VALUES + 255 };
  const uint8_t tag = BLIZZ_SEPARATED << 3;
  uint8_t payload[6 + GAPS + VALUES] = {GAPS, 0, VALUES, 0, GAPS, 0};
  uint8_t tmp[SIZE];
  static blosclz_state state;
  payload[6] = 255;
  memset(input, 42, VALUES);
  int n = blosclz_compress_extended(9, input, VALUES, payload + 6 + GAPS, VALUES, &state);
  CHECK(n > 0 && n + 6 < VALUES);
  int size = 6 + GAPS + n;
  CHECK(blizz_decode_payload(tag, payload, size, output, SIZE, 1, tmp) == SIZE);
  for (int i = 0; i < SIZE; ++i) CHECK(output[i] == (i < 255 ? 0 : 42));
  CHECK(!blizz_decode_payload(tag, payload, size, output, SIZE - 1, 1, tmp));
  CHECK(!blizz_decode_payload(tag, payload, size - 1, output, SIZE, 1, tmp));
  CHECK(!blizz_decode_payload(tag, payload, 5, output, SIZE, 1, tmp));
  payload[7] = 255;  // More continuations than the declared lengths allow.
  CHECK(!blizz_decode_payload(tag, payload, size, output, SIZE, 1, tmp));
  payload[6] = payload[7] = 0;  // One gap left over.
  CHECK(!blizz_decode_payload(tag, payload, size, output, SIZE, 1, tmp));
  payload[4] = 0;
  CHECK(!blizz_decode_payload(tag, payload, size, output, SIZE, 1, tmp));
}

static void check_sparse_planes(void) {
  // A noisy low part keeps the plane retry active even at level 8.
  enum { SIZE = 65536 };
  uint8_t high = 0;
  for (int i = 0; i < SIZE; i += 4) {
    for (int j = 0; j < 3; ++j) input[i + j] = random_byte();
    uint8_t r = random_byte();
    if (r < 8) high += (r & 1) ? 1 : -1;
    input[i + 3] = high;
  }
  for (int level = 8; level <= 9; ++level) {
    blosc2_cparams cp = params(level, 4);
    cp.blocksize = SIZE;
    blosc2_context* cc = blosc2_create_cctx(cp);
    CHECK(cc);
    int n = blosc2_compress_ctx(cc, input, SIZE, buf, sizeof(buf));
    CHECK(n > 0 && n < SIZE);
    const uint8_t* tag = buf + BLOSC_EXTENDED_HEADER_LENGTH + 8;
    CHECK((*tag >> 3) == BLIZZ_PLANES);
    const uint8_t* plane = tag + 1;
    for (int p = 0; p < 3; ++p) {
      CHECK(buf + n - plane >= 4);
      int bytes = plane[1] | (plane[2] << 8) | (plane[3] << 16);
      CHECK(buf + n - plane >= 4 + bytes);
      plane += 4 + bytes;
    }
    CHECK(plane < buf + n && *plane == 3);  // Signed steps.
    CHECK(blosc2_decompress(buf, n, output, SIZE) == SIZE && !memcmp(input, output, SIZE));
    blosc2_free_ctx(cc);
  }

  const uint8_t tag = BLIZZ_PLANES << 3;
  // Gap 126, then 127, then an escaped value.
  uint8_t plane[] = {3, 6, 0, 0, 253, 0, 2, 255, 0, 42};
  CHECK(blizz_decode_payload(tag, plane, sizeof(plane), output, 256, 1, NULL) == 256);
  CHECK(output[126] == 1 && output[254] == 255 && output[255] == 42);
  CHECK(!blizz_decode_payload(tag, plane, sizeof(plane), output, 255, 1, NULL));
  plane[8] = 127;
  CHECK(!blizz_decode_payload(tag, plane, sizeof(plane), output, 256, 1, NULL));
  plane[1] = 4;
  CHECK(!blizz_decode_payload(tag, plane, 8, output, 256, 1, NULL));
  plane[1] = 2;
  CHECK(!blizz_decode_payload(tag, plane, 6, output, 256, 1, NULL));
}

static void check_huffman_streams(void) {
  // Two one-bit codes, four alternating streams, one extra bit in the last.
  uint8_t plane[] = {
    4, 56, 0, 0, 7,
    2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 13, 42,
    8, 0, 0, 8, 0, 0, 8, 0, 0,
    0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55,
    0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55,
    0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55,
    0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0
  };
  const uint8_t tag = BLIZZ_PLANES << 3;
  CHECK(blizz_decode_payload(tag, plane, sizeof(plane), output, 258, 1, NULL) == 258);
  CHECK(output[0] == 7);
  for (int i = 1; i < 258; ++i) CHECK(output[i] == ((i & 1) ? 13 : 42));

  // Keep the plane length consistent while truncating each part of the header and streams.
  for (int n = 1; n < 56; ++n) {
    plane[1] = (uint8_t)n;
    CHECK(!blizz_decode_payload(tag, plane, n + 4, output, 258, 1, NULL));
  }
  plane[1] = 56;
  plane[sizeof(plane) - 1] = 1;  // Nonzero padding.
  CHECK(!blizz_decode_payload(tag, plane, sizeof(plane), output, 258, 1, NULL));
  plane[sizeof(plane) - 1] = 0;
  plane[18] = 9;  // One extra byte in stream zero.
  CHECK(!blizz_decode_payload(tag, plane, sizeof(plane), output, 258, 1, NULL));
  plane[18] = 8;
  plane[17] = 13;  // Duplicate symbol.
  CHECK(!blizz_decode_payload(tag, plane, sizeof(plane), output, 258, 1, NULL));
  plane[17] = 42;
  plane[5] = 1;  // Incomplete codebook.
  CHECK(!blizz_decode_payload(tag, plane, sizeof(plane), output, 258, 1, NULL));
  plane[5] = 3;  // Oversubscribed codebook.
  CHECK(!blizz_decode_payload(tag, plane, sizeof(plane), output, 258, 1, NULL));
  plane[5] = 2;
  plane[0] = 2;  // Reserved plane mode.
  CHECK(!blizz_decode_payload(tag, plane, sizeof(plane), output, 258, 1, NULL));
}

static void check_huffman_depths(void) {
  // A Fibonacci tail pushes the unconstrained tree past 11 bits. A dominant
  // symbol gives the decoder room for triples, including a partial final one.
  static const int fib[] = {1, 1, 2, 3, 5, 8, 13, 21, 34, 55, 89, 144, 233, 377};
  int pos = 0;
  for (size_t i = 0; i < sizeof(fib) / sizeof(fib[0]); ++i) {
    for (int j = 0; j < fib[i]; ++j) input[pos++] = (uint8_t)(i + 10);
  }
  while (pos < 4092) {
    input[pos] = pos % 2 ? 1 : (uint8_t)(pos % 9);
    ++pos;
  }
  uint32_t rnd = 1234;
  for (int i = pos - 1; i > 0; --i) {
    rnd = rnd * 1664525u + 1013904223u;
    int j = (int)(rnd % (uint32_t)(i + 1));
    uint8_t tmp = input[i];
    input[i] = input[j];
    input[j] = tmp;
  }
  blosc2_context* cc = blosc2_create_cctx(params(9, 1));
  CHECK(cc);
  for (int len = 4092; len < 4096; ++len) {
    input[len - 1] = 1;
    int n = blosc2_compress_ctx(cc, input, len, buf, sizeof(buf));
    CHECK(n > 0 && n < len);
    const uint8_t* tag = buf + BLOSC_EXTENDED_HEADER_LENGTH + 8;
    CHECK((*tag >> 3) == BLIZZ_PLANES && tag[1] == 4);
    CHECK(tag[16] != 0);  // Count of 11-bit codes after the literal.
    CHECK(blosc2_compress_ctx(cc, input, len, buf, n - 1) <= 0);
    CHECK(blosc2_compress_ctx(cc, input, len, buf, n) == n);
    output[len] = 0xa5;
    CHECK(blosc2_decompress(buf, n, output, len) == len && !memcmp(input, output, len));
    CHECK(output[len] == 0xa5);
  }
  blosc2_free_ctx(cc);
}

static void check_huffman_steps(void) {
  // A pair of independent random walks produces mostly zero deltas and occasional ±1s.
  enum { SIZE = 131072 };
  uint8_t x[2] = {0, 0};
  for (int i = 0; i < SIZE; ++i) {
    uint8_t r = random_byte();
    if (r < 32) x[i & 1] += (r & 1) ? 1 : -1;
    input[i] = x[i & 1];
  }
  blosc2_cparams cp = params(9, 2);
  cp.blocksize = SIZE;
  blosc2_context* cc = blosc2_create_cctx(cp);
  CHECK(cc);
  int n = blosc2_compress_ctx(cc, input, SIZE, buf, sizeof(buf));
  CHECK(n > 0 && n < SIZE / 10);
  uint8_t* tag = buf + BLOSC_EXTENDED_HEADER_LENGTH + 8;
  CHECK((*tag >> 3) == BLIZZ_PLANES && tag[1] == 5);
  CHECK(blosc2_decompress(buf, n, output, SIZE) == SIZE && !memcmp(input, output, SIZE));
  tag[5] = tag[6] = tag[7] = 255;  // Intermediate length cannot exceed a plane.
  CHECK(blosc2_decompress(buf, n, output, SIZE) < 0);
  tag[5] = tag[6] = tag[7] = 0;
  CHECK(blosc2_decompress(buf, n, output, SIZE) < 0);
  blosc2_free_ctx(cc);
}

static void check_plane_budget(void) {
  // A constant high byte gets about 2x with LZ. Levels 8 and 9 should retry.
  enum { SIZE = 65536 };
  for (int i = 0; i < SIZE; i += 2) {
    input[i] = (uint8_t)((random_byte() & 63) * 197);
    input[i + 1] = 0;
  }
  int previous = SIZE;
  for (int level = 7; level <= 9; ++level) {
    blosc2_cparams cp = params(level, 2);
    cp.blocksize = SIZE;
    blosc2_context* cc = blosc2_create_cctx(cp);
    CHECK(cc);
    int n = blosc2_compress_ctx(cc, input, SIZE, buf, SIZE + BLOSC2_MAX_OVERHEAD);
    CHECK(n > 0 && (level == 9 ? n == previous : n < previous));
    previous = n;
    int mode = buf[BLOSC_EXTENDED_HEADER_LENGTH + 8] >> 3;
    CHECK(mode == (level == 7 ? BLIZZ_EXTENDED_LZ : BLIZZ_PLANES));
    CHECK(blosc2_decompress(buf, n, output, SIZE) == SIZE && !memcmp(input, output, SIZE));
    blosc2_free_ctx(cc);
  }
}

static void check_tokens(void) {
  static blosclz_state state;
  // Cross the literal limit and multiple 16-bit match extensions.
  for (int i = 0; i < N; ++i) input[i] = i < 70000 ? random_byte() : 42;
  for (int level = 1; level <= 9; level += 2) {
    int n = blosclz_compress_extended(level, input, N, buf, N, &state);
    CHECK(n > 0 && n < 71000);
    CHECK(blosclz_decompress_extended(buf, n, output, N) == N && !memcmp(input, output, N));
    CHECK(blosclz_decompress_extended(buf, n, output, N - 1) == 0);
    CHECK(blosclz_decompress_extended(buf, n - 1, output, N) != N);
    CHECK(blosclz_compress_extended(level, input, N, buf, n - 1, &state) == 0);
  }
  // The random prefix is a single literal run. Check both length boundaries.
  const int lengths[] = {31, 32, 63, 64, 318, 319};
  for (size_t i = 0; i < sizeof(lengths) / sizeof(lengths[0]); ++i) {
    int len = lengths[i];
    int n = blosclz_compress_extended(9, input, len, buf, N, &state);
    CHECK(n == len + (len < 64 ? 1 : len < 319 ? 2 : 4));
    CHECK(blosclz_decompress_extended(buf, n, output, len) == len && !memcmp(input, output, len));
    CHECK(!blosclz_decompress_extended(buf, n - 1, output, len));
  }
  // The last one-byte length (264) and first two-byte length (265) at distance one.
  const uint8_t boundary[] = {0x40, 42, 0xe0, 255, 0, 0x60, 0, 0, 0, 0, 43};
  memset(input, 42, 530);
  input[530] = 43;
  CHECK(blosclz_decompress_extended(boundary, sizeof(boundary), output, 531) == 531);
  CHECK(!memcmp(input, output, 531));
  CHECK(!blosclz_decompress_extended(boundary, sizeof(boundary), output, 529));
  const uint8_t literal[] = {0x7f, 255, 0};
  const uint8_t match[] = {0x40, 42, 0x60, 255, 255, 0};
  CHECK(!blosclz_decompress_extended(literal, sizeof(literal), output, N));
  CHECK(!blosclz_decompress_extended(match, sizeof(match), output, N));
  const uint8_t palette[] = {3, 11, 12, 13, 3};
  const uint8_t sparse[] = {255, 255};
  CHECK(!blizz_decode_payload(BLIZZ_PALETTE << 3, palette, sizeof(palette), output, 4, 1, NULL));
  CHECK(!blizz_decode_payload(BLIZZ_SPARSE << 3, sparse, sizeof(sparse), output, N, 1, NULL));
}

int main(void) {
  blosc2_init();
  check_public_codec();
  check_auto_shuffle();
  check_repetitive_planes();
  for (int ts = 2; ts <= 8; ts *= 2) check_bitshuffle_preview(ts);
  check_auto_blocksize(1, 1, 128);
  check_auto_blocksize(5, 12, 128);
  check_auto_blocksize(9, 16, 64);
  check_tokens();
  check_direct_planes();
  check_nf12_blocks();
  for (int level = 1; level <= 6; ++level) check_tag(level, BLIZZ_EXTENDED_LZ);
  check_tag(7, BLIZZ_PALETTE);
  check_tag(7, BLIZZ_SPARSE);
  check_tag(7, BLIZZ_PLANES);
  check_tag(8, BLIZZ_PLANES);
  check_tag(9, BLIZZ_PLANES);
  check_huffman_streams();
  check_huffman_depths();
  check_huffman_steps();
  check_plane_budget();
  check_sparse_blocks();
  check_sparse_planes();
  check_separated_bytes();
  check_separated_payload();
  const int widths[] = {1, 2, 3, 4, 8};
  for (size_t i = 0; i < sizeof(widths) / sizeof(*widths); ++i) {
    check_levels(widths[i], 1);
    check_levels(widths[i], 4);
  }
  for (int i = 0; i < 5; ++i) {
    blosc2_cparams cp = params(9, 4);
    blosc2_prefilter_params pre = {0};
    if (i == 0) cp.filters[BLOSC2_MAX_FILTERS - 1] = BLOSC_SHUFFLE;
    if (i == 1) cp.compcode_meta = 1;
    if (i == 2) cp.splitmode = BLOSC_ALWAYS_SPLIT;
    if (i == 4) {
      cp.prefilter = copy_prefilter;
      cp.preparams = &pre;
    }
    blosc2_context* cc = blosc2_create_cctx(cp);
    CHECK(cc);
    if (i == 3) CHECK(blosc2_ctx_set_blosc1_format(cc, true) == 0);
    if (i == 4) CHECK(blosc2_set_prefilter_full_write(cc, true) == 0);
    CHECK(blosc2_compress_ctx(cc, input, N, buf, sizeof(buf)) < 0);
    blosc2_free_ctx(cc);
  }
  blosc2_destroy();
  return 0;
}
