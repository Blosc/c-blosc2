/* Adapt2 levels, stream formats and malformed payloads. BSD 3-Clause. */
#include "blosc2.h"
#include "blosc2/codecs-registry.h"
#include "adapt2.h"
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
  cp.compcode = BLOSC_CODEC_ADAPT2;
  cp.clevel = level;
  cp.typesize = ts;
  memset(cp.filters, 0, sizeof(cp.filters));
  return cp;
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
      case ADAPT2_PALETTE: input[i] = (uint8_t)((random_byte() & 15) * 17); break;
      case ADAPT2_SPARSE: input[i] = i % 313 ? 0 : (random_byte() | 1); break;
      case ADAPT2_PLANES: input[i] = (uint8_t)((random_byte() & 63) * 197); break;
      default: input[i] = (uint8_t)(i % 57);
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
  if (mode == ADAPT2_PLANES) {
    // Exercise every initial lane and the exact output budget for a single plane.
    for (int size = SIZE - 3; size <= SIZE; ++size) {
      n = blosc2_compress_ctx(cc, input, size, buf, size + BLOSC2_MAX_OVERHEAD);
      CHECK(n > 0 && n < size && (*tag >> 3) == ADAPT2_PLANES);
      CHECK(blosc2_compress_ctx(cc, input, size, buf, n - 1) <= 0);
      CHECK(blosc2_compress_ctx(cc, input, size, buf, n) == n);
      CHECK(blosc2_decompress_ctx(dc, buf, n, output, size) == size && !memcmp(input, output, size));
    }
    CHECK(tag[1] == 2);  // rANS
    tag[7] = tag[8] = 0;  // zero frequency
    CHECK(blosc2_decompress_ctx(dc, buf, n, output, SIZE) < 0);
    tag[1] = 255;
    CHECK(blosc2_decompress_ctx(dc, buf, n, output, SIZE) < 0);
  }
  const uint8_t bad[] = {0, 3, 0x10, 0x1e, 0x38, 0x80};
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
    for (int level = 7; level <= 9; ++level) {
      blosc2_cparams cp = params(level, 4);
      cp.blocksize = SIZE;
      blosc2_context* cc = blosc2_create_cctx(cp);
      CHECK(cc);
      int n = blosc2_compress_ctx(cc, input, SIZE, buf, sizeof(buf));
      CHECK(n > 0 && n < SIZE);
      int mode = level == 7 ? ADAPT2_SPARSE : ADAPT2_SEPARATED;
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
    for (int level = 8; level <= 9; ++level) {
      blosc2_cparams cp = params(level, 1);
      cp.blocksize = SIZE;
      blosc2_context* cc = blosc2_create_cctx(cp);
      CHECK(cc);
      int n = blosc2_compress_ctx(cc, input, SIZE, buf, sizeof(buf));
      CHECK(n > 0 && n < SIZE);
      CHECK(buf[BLOSC_EXTENDED_HEADER_LENGTH + 8] == ((ADAPT2_SEPARATED << 3) | (delta << 2)));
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
  const uint8_t tag = ADAPT2_SEPARATED << 3;
  uint8_t payload[6 + GAPS + VALUES] = {GAPS, 0, VALUES, 0, GAPS, 0};
  uint8_t tmp[SIZE];
  static blosclz_state state;
  payload[6] = 255;
  memset(input, 42, VALUES);
  int n = blosc2lz_compress(input, VALUES, payload + 6 + GAPS, VALUES, &state);
  CHECK(n > 0 && n + 6 < VALUES);
  int size = 6 + GAPS + n;
  CHECK(adapt2_decode_payload(tag, payload, size, output, SIZE, 1, tmp) == SIZE);
  for (int i = 0; i < SIZE; ++i) CHECK(output[i] == (i < 255 ? 0 : 42));
  CHECK(!adapt2_decode_payload(tag, payload, size, output, SIZE - 1, 1, tmp));
  CHECK(!adapt2_decode_payload(tag, payload, size - 1, output, SIZE, 1, tmp));
  CHECK(!adapt2_decode_payload(tag, payload, 5, output, SIZE, 1, tmp));
  payload[7] = 255;  // More continuations than the declared lengths allow.
  CHECK(!adapt2_decode_payload(tag, payload, size, output, SIZE, 1, tmp));
  payload[6] = payload[7] = 0;  // One gap left over.
  CHECK(!adapt2_decode_payload(tag, payload, size, output, SIZE, 1, tmp));
  payload[4] = 0;
  CHECK(!adapt2_decode_payload(tag, payload, size, output, SIZE, 1, tmp));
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
    CHECK((*tag >> 3) == ADAPT2_PLANES);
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

  const uint8_t tag = ADAPT2_PLANES << 3;
  // Gap 126, then 127, then an escaped value.
  uint8_t plane[] = {3, 6, 0, 0, 253, 0, 2, 255, 0, 42};
  CHECK(adapt2_decode_payload(tag, plane, sizeof(plane), output, 256, 1, NULL) == 256);
  CHECK(output[126] == 1 && output[254] == 255 && output[255] == 42);
  CHECK(!adapt2_decode_payload(tag, plane, sizeof(plane), output, 255, 1, NULL));
  plane[8] = 127;
  CHECK(!adapt2_decode_payload(tag, plane, sizeof(plane), output, 256, 1, NULL));
  plane[1] = 4;
  CHECK(!adapt2_decode_payload(tag, plane, 8, output, 256, 1, NULL));
  plane[1] = 2;
  CHECK(!adapt2_decode_payload(tag, plane, 6, output, 256, 1, NULL));
}

static void check_rans_refills(void) {
  // Equal frequencies, four refill words in stream order, then three tail bytes.
  uint8_t plane[] = {
    2, 31, 0, 0,                      // rANS plane and payload size
    1, 0, 0, 8, 1, 0, 8,              // symbols 0 and 1, each with frequency 2048
    0, 0, 1, 0, 255, 27, 1, 0,        // initial states
    0, 0, 1, 0, 255, 139, 0, 0,
    0, 248, 0, 0, 0, 248, 0, 0
  };
  const uint8_t tag = ADAPT2_PLANES << 3;
  CHECK(adapt2_decode_payload(tag, plane, sizeof(plane), output, 67, 1, NULL) == 67);
  for (int i = 0; i < 67; ++i) CHECK(output[i] == (i & 1));
  // Truncate inside the plane, keeping the outer length consistent.
  for (int missing = 1; missing <= 8; ++missing) {
    --plane[1];
    CHECK(!adapt2_decode_payload(tag, plane, sizeof(plane) - missing, output, 67, 1, NULL));
  }
}

static void check_plane_budget(void) {
  // A constant high byte gets about 2x with LZ. Only level 9 should retry.
  enum { SIZE = 65536 };
  for (int i = 0; i < SIZE; i += 2) {
    input[i] = (uint8_t)((random_byte() & 63) * 197);
    input[i + 1] = 0;
  }
  int previous = SIZE;
  for (int level = 8; level <= 9; ++level) {
    blosc2_cparams cp = params(level, 2);
    cp.blocksize = SIZE;
    blosc2_context* cc = blosc2_create_cctx(cp);
    CHECK(cc);
    int n = blosc2_compress_ctx(cc, input, SIZE, buf, SIZE + BLOSC2_MAX_OVERHEAD);
    CHECK(n > 0 && n < previous);
    previous = n;
    int mode = buf[BLOSC_EXTENDED_HEADER_LENGTH + 8] >> 3;
    CHECK(mode == (level == 8 ? ADAPT2_BLOSC2LZ : ADAPT2_PLANES));
    CHECK(blosc2_decompress(buf, n, output, SIZE) == SIZE && !memcmp(input, output, SIZE));
    blosc2_free_ctx(cc);
  }
}

static void check_tokens(void) {
  static blosclz_state state;
  // Cross the literal limit and multiple 16-bit match extensions.
  for (int i = 0; i < N; ++i) input[i] = i < 70000 ? random_byte() : 42;
  int n = blosc2lz_compress(input, N, buf, N, &state);
  CHECK(n > 0 && n < 71000);
  CHECK(blosc2lz_decompress(buf, n, output, N) == N && !memcmp(input, output, N));
  CHECK(blosc2lz_decompress(buf, n, output, N - 1) == 0);
  CHECK(blosc2lz_decompress(buf, n - 1, output, N) != N);
  CHECK(blosc2lz_compress(input, N, buf, n - 1, &state) == 0);
  const uint8_t literal[] = {0x3f, 255, 0};
  const uint8_t match[] = {0x20, 42, 0xe0, 255, 255, 255, 0};
  CHECK(!blosc2lz_decompress(literal, sizeof(literal), output, N));
  CHECK(!blosc2lz_decompress(match, sizeof(match), output, N));
  const uint8_t palette[] = {3, 11, 12, 13, 3};
  const uint8_t sparse[] = {255, 255};
  CHECK(!adapt2_decode_payload(ADAPT2_PALETTE << 3, palette, sizeof(palette), output, 4, 1, NULL));
  CHECK(!adapt2_decode_payload(ADAPT2_SPARSE << 3, sparse, sizeof(sparse), output, N, 1, NULL));
}

int main(void) {
  blosc2_init();
  CHECK(blosc2_compname_to_compcode("adapt2") == BLOSC_CODEC_ADAPT2);
  check_tokens();
  for (int level = 1; level <= 5; ++level) check_tag(level, BLOSC_ADAPT1_BLOSCLZ);
  check_tag(6, ADAPT2_BLOSC2LZ);
  check_tag(7, ADAPT2_PALETTE);
  check_tag(7, ADAPT2_SPARSE);
  check_tag(8, ADAPT2_PLANES);
  check_tag(9, ADAPT2_PLANES);
  check_rans_refills();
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
  for (int i = 0; i < 3; ++i) {
    blosc2_cparams cp = params(9, 4);
    if (i == 0) cp.filters[BLOSC2_MAX_FILTERS - 1] = BLOSC_SHUFFLE;
    if (i == 1) cp.compcode_meta = 1;
    if (i == 2) cp.splitmode = BLOSC_ALWAYS_SPLIT;
    blosc2_context* cc = blosc2_create_cctx(cp);
    CHECK(cc && blosc2_compress_ctx(cc, input, N, buf, sizeof(buf)) < 0);
    blosc2_free_ctx(cc);
  }
  blosc2_destroy();
  return 0;
}
