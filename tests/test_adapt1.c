/* Adapt1 stream selection and lossless round trips. BSD 3-Clause. */
#include "blosc2.h"
#include "blosc2/codecs-registry.h"
#include "adapt1.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "Failed at line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static int32_t load32(const uint8_t* p) {
  return (int32_t)(p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24);
}

static blosc2_cparams params(void) {
  blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
  cp.compcode = BLOSC_CODEC_ADAPT1;
  memset(cp.filters, 0, sizeof(cp.filters));
  return cp;
}

static void check_tags(int codec) {
  enum { N = 32768 };
  uint8_t input[N], output[N], buf[N + BLOSC2_MAX_OVERHEAD];
  for (int i = 0; i < N / 4; ++i) {
    input[4*i] = (uint8_t)(i % 7);       // periodic, no equal neighbors
    input[4*i + 1] = (uint8_t)(i / 32); // long runs
    input[4*i + 2] = 0;                  // zero token
    input[4*i + 3] = 42;                 // RLE token
  }
  blosc2_cparams cp = params();
  cp.compcode_meta = codec;
  cp.typesize = 4;
  cp.blocksize = N;
  cp.clevel = 5;
  blosc2_context* cc = blosc2_create_cctx(cp);
  blosc2_context* dc = blosc2_create_dctx(BLOSC2_DPARAMS_DEFAULTS);
  CHECK(cc && dc);
  int n = blosc2_compress_ctx(cc, input, N, buf, sizeof(buf));
  CHECK(n > 0 && n < N && !(buf[BLOSC2_CHUNK_FLAGS] & 0x10));
  for (int i = 0; i < BLOSC2_MAX_FILTERS; ++i) CHECK(!buf[BLOSC2_CHUNK_FILTER_CODES + i]);
  int start = load32(buf + BLOSC_EXTENDED_HEADER_LENGTH);
  int tag = start + 4;
  for (int i = 0; i < 2; ++i) {
    int len = load32(buf + start);
    CHECK(len > 1 && len < N / 4);
    CHECK(buf[start + 4] == ((codec << 3) | BLOSC_SHUFFLE | (i ? 4 : 0)));
    start += len + 4;
  }
  CHECK(load32(buf + start) == 0 && load32(buf + start + 4) == -42);
  CHECK(blosc2_decompress_ctx(dc, buf, n, output, N) == N && !memcmp(input, output, N));
  buf[tag] = BLOSC_SHUFFLE;  // codec 0 inherits the user's choice
  CHECK(blosc2_decompress_ctx(dc, buf, n, output, N) == N && !memcmp(input, output, N));
  const uint8_t invalid[] = {0, 2, 3, 0x19, 0x41, 0x81};
  for (size_t i = 0; i < sizeof(invalid); ++i) {
    buf[tag] = invalid[i];
    CHECK(blosc2_decompress_ctx(dc, buf, n, output, N) < 0);
  }
  buf[tag] = BLOSC_SHUFFLE;
  buf[tag - 4] = 1;
  memset(buf + tag - 3, 0, 3);
  CHECK(blosc2_decompress_ctx(dc, buf, n, output, N) < 0);
  blosc2_free_ctx(dc);
  blosc2_free_ctx(cc);
}

static void check_roundtrip(int ts, int meta, int split, int threads) {
  enum { N = 65539 };
  static uint8_t src[N], dst[N], buf[N + BLOSC2_MAX_OVERHEAD];
  blosc2_cparams cp = params();
  cp.compcode_meta = meta;
  cp.blocksize = 8192 / ts * ts;
  cp.typesize = ts;
  cp.splitmode = split ? BLOSC_ALWAYS_SPLIT : BLOSC_NEVER_SPLIT;
  cp.nthreads = threads;
  cp.clevel = threads == 1 ? 1 : 9;
  blosc2_dparams dp = BLOSC2_DPARAMS_DEFAULTS;
  dp.nthreads = threads;
  blosc2_context* cc = blosc2_create_cctx(cp);
  blosc2_context* dc = blosc2_create_dctx(dp);
  CHECK(cc && dc);
  uint32_t rnd = 1234;
  for (int pass = 0; pass < 2; ++pass) {
    for (int i = 0; i < N; ++i) {
      rnd = rnd * 1664525u + 1013904223u;
      src[i] = pass || (ts > 1 && i % ts == 0) ? (uint8_t)(rnd >> 24) : (uint8_t)(i / 80);
    }
    int n = blosc2_compress_ctx(cc, src, N, buf, sizeof(buf));
    CHECK(n > 0 && n <= (int)sizeof(buf));
    CHECK(blosc2_decompress_ctx(dc, buf, n, dst, N) == N && !memcmp(src, dst, N));
    int start = cp.blocksize / ts - 3;
    CHECK(blosc2_getitem_ctx(dc, buf, n, start, 17, dst, 17 * ts) == 17 * ts);
    CHECK(!memcmp(src + start * ts, dst, 17 * ts));
    CHECK(blosc2_compress_ctx(cc, src, N, buf, 64) <= 0);
  }
  blosc2_free_ctx(cc);
  blosc2_free_ctx(dc);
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
  blosc2_cparams cp = params();
  cp.blocksize = B;
  cp.typesize = 2;
  cp.compcode_meta = BLOSC_ADAPT1_AUTO_SHUFFLE | BLOSC_ADAPT1_LZ4;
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
  cp.splitmode = BLOSC_ALWAYS_SPLIT;
  cc = blosc2_create_cctx(cp);
  CHECK(cc && blosc2_compress_ctx(cc, input, N, buf, sizeof(buf)) < 0);
  blosc2_free_ctx(cc);
}

static void check_repetitive_planes(void) {
  enum { N = 32768 };
  static uint8_t input[N], output[N], buf[N + BLOSC2_MAX_OVERHEAD];
  const uint8_t meta = BLOSC_ADAPT1_AUTO_SHUFFLE;
  for (int i = 0; i < N / 4; ++i) {
    // Two fully varying planes, five changes in the first 63 pairs, and padding.
    input[4*i] = input[4*i + 1] = (uint8_t)(i % 2 ? 255 : 0);
    input[4*i + 2] = (uint8_t)(i / 12);
  }
  CHECK(adapt1_choose_shuffle(input, N, 4, 3, meta) == BLOSC_SHUFFLE);
  CHECK(adapt1_choose_shuffle(input, N, 4, 4, meta) == BLOSC_BITSHUFFLE);
  CHECK(adapt1_choose_shuffle(input, N, 4, 3, meta | BLOSC_ADAPT1_LZ4) == BLOSC_BITSHUFFLE);
  CHECK(adapt1_choose_shuffle(input, N, 4, 3, meta | BLOSC_ADAPT1_NEVER_DELTA) == BLOSC_BITSHUFFLE);

  // Verify that the encoder passes the level through and records the chosen layout.
  for (int level = 3; level <= 4; ++level) {
    blosc2_cparams cp = params();
    cp.compcode_meta = meta;
    cp.clevel = level;
    cp.typesize = 4;
    cp.blocksize = N;
    blosc2_context* cc = blosc2_create_cctx(cp);
    blosc2_context* dc = blosc2_create_dctx(BLOSC2_DPARAMS_DEFAULTS);
    CHECK(cc && dc);
    int n = blosc2_compress_ctx(cc, input, N, buf, sizeof(buf));
    CHECK(n > 0 && n < N);
    int off = load32(buf + BLOSC_EXTENDED_HEADER_LENGTH);
    CHECK(off > 0 && off < n - 4);
    CHECK((buf[off + 4] & 7) == (level == 3 ? (BLOSC_SHUFFLE | 4) : BLOSC_BITSHUFFLE));
    CHECK(blosc2_decompress_ctx(dc, buf, n, output, N) == N && !memcmp(input, output, N));
    blosc2_free_ctx(dc);
    blosc2_free_ctx(cc);
  }

  // A sixth change drops the plane below the 58-pair cutoff.
  input[4*63 + 2]++;
  CHECK(adapt1_choose_shuffle(input, N, 4, 3, meta) == BLOSC_BITSHUFFLE);
  input[4*63 + 2]--;
  for (int i = 0; i < 64; ++i) input[4*i + 1] = 0;
  CHECK(adapt1_choose_shuffle(input, N, 4, 9, meta) == BLOSC_SHUFFLE);
  // Three repetitive planes must not hide unused bits in a changing low byte.
  for (int i = 0; i < 64; ++i) input[4*i] &= 0x0f;
  CHECK(adapt1_choose_shuffle(input, N, 4, 1, meta) == BLOSC_BITSHUFFLE);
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
  const uint8_t meta = BLOSC_ADAPT1_AUTO_SHUFFLE | BLOSC_ADAPT1_BLOSCLZ;
  for (int i = 0; i < 3; ++i) {
    for (int level = 1; level <= 8; ++level) {
      CHECK(adapt1_choose_shuffle(input + i * B, B, ts, level, meta) == BLOSC_BITSHUFFLE);
      CHECK(adapt1_skip_bitshuffle(input + i * B, B, ts, level, meta, output) == (i == 0));
    }
  }
  CHECK(!adapt1_skip_bitshuffle(input, B, ts, 9, meta, output));
  CHECK(!adapt1_skip_bitshuffle(input, B, ts, 5, BLOSC_ADAPT1_LZ4, output));
  CHECK(!adapt1_skip_bitshuffle(input, B - 1, ts, 5, meta, output));
  CHECK(!adapt1_skip_bitshuffle(input, 8192, ts, 5, meta, output));

  blosc2_cparams cp = params();
  cp.blocksize = B;
  cp.typesize = ts;
  cp.clevel = 5;
  cp.compcode_meta = meta;
  cp.splitmode = BLOSC_NEVER_SPLIT;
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

static void check_auto_blocksize(int split, int level, int threads, int expected_kib) {
  enum { N = 1024 * 1024 };
  static uint8_t input[N] = {1}, buf[N + BLOSC2_MAX_OVERHEAD];
  blosc2_cparams cp = params();
  cp.typesize = 8;
  cp.clevel = level;
  cp.nthreads = threads;
  if (!split) cp.compcode_meta = BLOSC_ADAPT1_AUTO_SHUFFLE | BLOSC_ADAPT1_LZ4;
  cp.splitmode = split ? BLOSC_ALWAYS_SPLIT : BLOSC_NEVER_SPLIT;
  blosc2_context* cc = blosc2_create_cctx(cp);
  CHECK(cc);
  CHECK(blosc2_compress_ctx(cc, input, 32768, buf, sizeof(buf)) > 0);
  CHECK(blosc2_compress_ctx(cc, input, N, buf, sizeof(buf)) > 0);
  CHECK(load32(buf + BLOSC2_CHUNK_BLOCKSIZE) == expected_kib * 1024);
  blosc2_free_ctx(cc);
}

static void check_invalid_params(void) {
  uint8_t input[4096] = {1}, buf[4096 + BLOSC2_MAX_OVERHEAD];
  const uint8_t invalid[] = {3, 0x80, BLOSC_ADAPT1_ALWAYS_DELTA | BLOSC_ADAPT1_NEVER_DELTA,
                             BLOSC_ADAPT1_AUTO_SHUFFLE | BLOSC_ADAPT1_BITSHUFFLE,
                             BLOSC_ADAPT1_AUTO_SHUFFLE | BLOSC_ADAPT1_ALWAYS_DELTA, 0};
  for (size_t i = 0; i < sizeof(invalid); ++i) {
    blosc2_cparams cp = params();
    cp.typesize = 4;
    cp.compcode_meta = invalid[i];
    if (!invalid[i]) cp.filters[BLOSC2_MAX_FILTERS - 1] = BLOSC_SHUFFLE;
    blosc2_context* cc = blosc2_create_cctx(cp);
    CHECK(cc && blosc2_compress_ctx(cc, input, sizeof(input), buf, sizeof(buf)) < 0);
    blosc2_free_ctx(cc);
  }
}

int main(void) {
  blosc2_init();
  CHECK(blosc2_compname_to_compcode("adapt1") == BLOSC_CODEC_ADAPT1);
  check_invalid_params();
  check_auto_shuffle();
  check_repetitive_planes();
  for (int ts = 2; ts <= 8; ts *= 2) check_bitshuffle_preview(ts);
  for (int split = 0; split < 2; ++split) {
    check_auto_blocksize(split, 1, 1, 128);
    check_auto_blocksize(split, 5, 12, 128);
    check_auto_blocksize(split, 9, 16, 64);
  }
  check_tags(BLOSC_ADAPT1_BLOSCLZ);
  check_tags(BLOSC_ADAPT1_LZ4);
  const int sizes[] = {1, 2, 3, 4, 8};
  const int modes[] = {0, BLOSC_ADAPT1_LZ4, BLOSC_ADAPT1_BLOSCLZ | BLOSC_ADAPT1_NEVER_DELTA,
                       BLOSC_ADAPT1_LZ4 | BLOSC_ADAPT1_ALWAYS_DELTA,
                       BLOSC_ADAPT1_BLOSCLZ | BLOSC_ADAPT1_BITSHUFFLE,
                       BLOSC_ADAPT1_LZ4 | BLOSC_ADAPT1_BITSHUFFLE | BLOSC_ADAPT1_ALWAYS_DELTA};
  for (size_t i = 0; i < sizeof(sizes) / sizeof(*sizes); ++i) {
    check_roundtrip(sizes[i], BLOSC_ADAPT1_AUTO_SHUFFLE | BLOSC_ADAPT1_LZ4, 0, 4);
    check_roundtrip(sizes[i], BLOSC_ADAPT1_AUTO_SHUFFLE, 0, 1);
    for (size_t j = 0; j < sizeof(modes) / sizeof(*modes); ++j)
      for (int split = 0; split < 2; ++split)
        for (int threads = 1; threads <= 4; threads += 3)
          check_roundtrip(sizes[i], modes[j], split, threads);
  }
  blosc2_destroy();
  return 0;
}
