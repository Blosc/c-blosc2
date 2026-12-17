/* Blosc2LZ compression levels on raw arrays. BSD 3-Clause. */
#include "blosc2.h"
#include "../blosc/blosc2lz.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "Failed at line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static int compare(const void* a, const void* b) {
  double x = *(const double*)a, y = *(const double*)b;
  return (x > y) - (x < y);
}

static int32_t load32(const uint8_t* p) {
  return (int32_t)(p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24);
}

// Inspect the final stored streams outside the timed region.
static void inspect(const uint8_t* p, int stored, int size, int block, int level,
                    int* encoded, int* delta, int* copies, int* bit) {
  if (p[BLOSC2_CHUNK_FLAGS] & BLOSC_MEMCPYED) {
    ++*copies;
    return;
  }
  if (stored == BLOSC_EXTENDED_HEADER_LENGTH) {
    return;
  }
  CHECK(p[BLOSC2_CHUNK_FLAGS] & 0x10);
  for (int i = 0; i < size; i += block) {
    int b = size - i < block ? size - i : block;
    int off = load32(p + BLOSC_EXTENDED_HEADER_LENGTH + 4 * (i / block));
    CHECK(off >= 0 && off <= stored - 4);
    int c = load32(p + off);
    off += 4;
    CHECK(c <= stored - off);
    if (c <= 0 || c == b) continue;
    ++*encoded;
    int mode = p[off] >> 3;
    if (mode == BLOSC2LZ_NF12) {
      CHECK(level <= 5 && p[off] == BLOSC2LZ_NF12_TAG);
      continue;
    }
    int limit = level <= 4 ? BLOSC2LZ_EXTENDED_LZ : BLOSC2LZ_SEPARATED;
    CHECK(mode >= BLOSC2LZ_EXTENDED_LZ && mode <= limit);
    CHECK(mode != BLOSC2LZ_PALETTE || level >= 7);
    CHECK(mode != BLOSC2LZ_PLANES || level >= 6);
    *delta += !!(p[off] & 4);
    *bit += (p[off] & 3) == BLOSC_BITSHUFFLE;
    CHECK((p[off] & 7) != (4 | BLOSC_BITSHUFFLE));
  }
}

static void measure(const char* name, int threads, int ts, int chunk, int size,
                    uint8_t* data, uint8_t* output, uint8_t* buf, int* lengths, int level) {
  blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
  blosc2_dparams dp = BLOSC2_DPARAMS_DEFAULTS;
  cp.typesize = ts;
  cp.compcode = BLOSC_BLOSC2LZ;
  cp.nthreads = dp.nthreads = threads;
  cp.clevel = level;
  memset(cp.filters, 0, sizeof(cp.filters));
  blosc2_context* cc = blosc2_create_cctx(cp);
  // Keep the final short chunk from changing the next pass's block size.
  blosc2_context* tail = size % chunk ? blosc2_create_cctx(cp) : NULL;
  blosc2_context* dc = blosc2_create_dctx(dp);
  CHECK(cc && dc && (size % chunk == 0 || tail));
  double speed[2];
  for (int op = 0; op < 2; ++op) {
    double times[5];
    int reps = op ? 5 : 3;
    for (int r = -1; r < reps; ++r) {
      blosc_timestamp_t start, end;
      blosc_set_timestamp(&start);
      for (int i = 0, j = 0; i < size; i += chunk, ++j) {
        int n = size - i < chunk ? size - i : chunk;
        uint8_t* p = buf + i + j * BLOSC2_MAX_OVERHEAD;
        if (!op) {
          lengths[j] = blosc2_compress_ctx(n == chunk ? cc : tail, data + i, n, p, n + BLOSC2_MAX_OVERHEAD);
          CHECK(lengths[j] > 0);
        }
        else {
          CHECK(blosc2_decompress_ctx(dc, p, lengths[j], output + i, n) == n);
        }
      }
      blosc_set_timestamp(&end);
      if (r >= 0) times[r] = blosc_elapsed_secs(start, end);
      if (op && (r < 0 || r == reps - 1)) CHECK(!memcmp(data, output, size));
    }
    qsort(times, reps, sizeof(double), compare);
    speed[op] = size / (1e9 * times[reps / 2]);
  }
  int stored = 0, encoded = 0, delta = 0, copies = 0, bit = 0;
  int first_block = load32(buf + BLOSC2_CHUNK_BLOCKSIZE);
  for (int i = 0, j = 0; i < size; i += chunk, ++j) {
    int n = size - i < chunk ? size - i : chunk;
    uint8_t* p = buf + i + j * BLOSC2_MAX_OVERHEAD;
    int actual = load32(p + BLOSC2_CHUNK_BLOCKSIZE);
    CHECK(actual > 0 && actual <= n && (n != chunk || actual == first_block));
    inspect(p, lengths[j], n, actual, level, &encoded, &delta, &copies, &bit);
    stored += lengths[j];
  }
  printf("%s,%d,Blosc2LZ,%d,0,auto,%d,%d,%.6f,%.4f,%.4f,%d,%d,%d,%d,%d,%d\n",
         name, threads, level, size, stored, (double)size / stored, speed[0], speed[1],
         encoded, delta, copies, chunk, first_block, bit);
  fflush(stdout);
  blosc2_free_ctx(cc);
  if (tail) blosc2_free_ctx(tail);
  blosc2_free_ctx(dc);
}

int main(int argc, char** argv) {
  if (argc != 6) {
    fprintf(stderr, "Usage: %s u8|u16|f32|f64 raw-file threads seed chunk-KiB\n", argv[0]);
    return 1;
  }
  int ts = !strcmp(argv[1], "u8") ? 1 : !strcmp(argv[1], "u16") ? 2 :
           !strcmp(argv[1], "f32") ? 4 : !strcmp(argv[1], "f64") ? 8 : 0;
  int threads = atoi(argv[3]);
  long kib = strtol(argv[5], NULL, 10);
  CHECK(ts && threads > 0 && threads <= INT16_MAX && kib > 0 && kib <= 1024 * 1024);
  int chunk = (int)kib * 1024;
  FILE* f = fopen(argv[2], "rb");
  CHECK(f && !fseek(f, 0, SEEK_END));
  long bytes = ftell(f);
  CHECK(bytes > 0 && bytes < 1000000000);
  int size = (int)bytes;
  CHECK(size % ts == 0);
  rewind(f);
  int count = (size + chunk - 1) / chunk;
  int* lengths = malloc(count * sizeof(int));
  uint8_t* data = malloc(size);
  uint8_t* output = malloc(size);
  uint8_t* buf = malloc(size + count * BLOSC2_MAX_OVERHEAD);
  CHECK(lengths && data && output && buf && fread(data, 1, size, f) == (size_t)size);
  fclose(f);
  int levels[] = {1, 2, 3, 4, 5, 6, 7, 8, 9};
  int n = 9;
  srand(atoi(argv[4]));
  blosc2_init();
  puts("data,threads,codec,level,split,pipeline,bytes,stored,ratio,encode,decode,encoded,delta_tags,copy_chunks,chunk,block,bit_tags");
  while (n > 0) {
    int i = rand() % n;
    measure(argv[1], threads, ts, chunk, size, data, output, buf, lengths, levels[i]);
    levels[i] = levels[--n];
  }
  blosc2_destroy();
  free(lengths);
  free(data);
  free(output);
  free(buf);
  return 0;
}
