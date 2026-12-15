/* Adapt1 and Adapt2 experiments on raw arrays. BSD 3-Clause. */
#include "blosc2.h"
#include "blosc2/codecs-registry.h"
#include "blosc2/filters-registry.h"
#include "../blosc/adapt2.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "Failed at line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

enum pipeline { SHUFFLE, DELTA, BIT, BIT_DELTA, LOCAL, LOCAL_DELTA, ADAPT, ADAPT_BIT, AUTO, COUNT };
static const char* names[] = {"shuffle", "delta", "bit", "bit-delta", "local", "local-delta", "adapt", "adapt-bit", "auto"};

typedef struct {
  int codec, level, split, pipeline;
} trial;

static int compare(const void* a, const void* b) {
  double x = *(const double*)a, y = *(const double*)b;
  return (x > y) - (x < y);
}

static int32_t load32(const uint8_t* p) {
  return (int32_t)(p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24);
}

// Inspect the final stored streams outside the timed region.
static void inspect(const uint8_t* p, int stored, int size, int block, trial t, int ts,
                    int* encoded, int* delta, int* copies, int* bit) {
  if (p[BLOSC2_CHUNK_FLAGS] & BLOSC_MEMCPYED) {
    ++*copies;
    return;
  }
  if (stored == BLOSC_EXTENDED_HEADER_LENGTH) {
    return;
  }
  CHECK(((p[BLOSC2_CHUNK_FLAGS] & 0x10) == 0) == t.split);
  for (int i = 0; i < size; i += block) {
    int b = size - i < block ? size - i : block;
    int streams = t.split && b == block ? ts : 1;
    int off = load32(p + BLOSC_EXTENDED_HEADER_LENGTH + 4 * (i / block));
    for (int j = 0; j < streams; ++j) {
      CHECK(off >= 0 && off <= stored - 4);
      int c = load32(p + off);
      off += 4;
      CHECK(c <= stored - off);
      if (c > 0 && c != b / streams) {
        ++*encoded;
        if (t.pipeline >= LOCAL) {
          int mode = p[off] >> 3;
          if (t.codec == BLOSC_CODEC_ADAPT2 && t.level >= 6) {
            int limit = t.level == 6 ? ADAPT2_BLOSC2LZ : t.level == 7 ? ADAPT2_SPARSE : ADAPT2_SEPARATED;
            CHECK(mode >= ADAPT2_BLOSC2LZ && mode <= limit);
          }
          else {
            CHECK(mode == (t.codec == BLOSC_LZ4 ? BLOSC_ADAPT1_LZ4 : BLOSC_ADAPT1_BLOSCLZ));
          }
          *delta += !!(p[off] & 4);
          *bit += (p[off] & 3) == BLOSC_BITSHUFFLE;
          if (t.pipeline == AUTO) CHECK((p[off] & 7) != (4 | BLOSC_BITSHUFFLE));
        }
      }
      off += c < 0 ? 1 : c;
    }
  }
}

static void measure(const char* name, int threads, int ts, int block, int chunk, int size,
                    uint8_t* data, uint8_t* output, uint8_t* buf, int* lengths, trial t, bool select_layout) {
  blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
  blosc2_dparams dp = BLOSC2_DPARAMS_DEFAULTS;
  cp.typesize = ts;
  cp.blocksize = block;
  cp.splitmode = t.split ? BLOSC_ALWAYS_SPLIT : BLOSC_NEVER_SPLIT;
  cp.nthreads = dp.nthreads = threads;
  cp.clevel = t.level;
  memset(cp.filters, 0, sizeof(cp.filters));
  if (t.codec == BLOSC_CODEC_ADAPT2) {
    cp.compcode = BLOSC_CODEC_ADAPT2;
  }
  else if (t.pipeline < LOCAL) {
    cp.compcode = t.codec;
    cp.filters[4] = t.pipeline >= BIT ? BLOSC_BITSHUFFLE : BLOSC_SHUFFLE;
    if (t.pipeline == DELTA || t.pipeline == BIT_DELTA) {
      cp.filters[5] = BLOSC_FILTER_BYTEDELTA;
      cp.filters_meta[5] = ts;
    }
  }
  else {
    cp.compcode = BLOSC_CODEC_ADAPT1;
    cp.compcode_meta = t.codec == BLOSC_LZ4 ? BLOSC_ADAPT1_LZ4 : BLOSC_ADAPT1_BLOSCLZ;
    if (t.pipeline == AUTO) cp.compcode_meta |= BLOSC_ADAPT1_AUTO_SHUFFLE;
    if (t.pipeline == ADAPT_BIT) cp.compcode_meta |= BLOSC_ADAPT1_BITSHUFFLE;
    if (t.pipeline == LOCAL) cp.compcode_meta |= BLOSC_ADAPT1_NEVER_DELTA;
    if (t.pipeline == LOCAL_DELTA) cp.compcode_meta |= BLOSC_ADAPT1_ALWAYS_DELTA;
  }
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
    if (block) CHECK(actual == (n < block ? n : block));
    inspect(p, lengths[j], n, actual, t, ts, &encoded, &delta, &copies, &bit);
    stored += lengths[j];
  }
  printf("%s,%d,%s,%d,%d,%s,%d,%d,%.6f,%.4f,%.4f,%d,%d,%d,%d,%d",
         name, threads, t.codec == BLOSC_CODEC_ADAPT2 ? "Adapt2" : t.codec == BLOSC_LZ4 ? "LZ4" : "BloscLZ", t.level, t.split,
         names[t.pipeline], size, stored, (double)size / stored, speed[0], speed[1], encoded, delta, copies,
         chunk, first_block);
  if (select_layout) printf(",%d", bit);
  putchar('\n');
  fflush(stdout);
  blosc2_free_ctx(cc);
  if (tail) blosc2_free_ctx(tail);
  blosc2_free_ctx(dc);
}

int main(int argc, char** argv) {
  bool auto_only = argc == 7 && !strcmp(argv[6], "auto");
  bool adapt2 = argc == 7 && !strcmp(argv[6], "adapt2");
  bool select_layout = adapt2 || auto_only || (argc == 7 && !strcmp(argv[6], "select"));
  if (argc != 5 && argc != 6 && !select_layout) {
    fprintf(stderr, "Usage: %s xgc|miranda|qwen|u8|u16|f32 raw-file threads seed [auto-chunk-KiB [select|auto|adapt2]]\n", argv[0]);
    return 1;
  }
  bool qwen = !strcmp(argv[1], "qwen"), xgc = !strcmp(argv[1], "xgc");
  bool u8 = !strcmp(argv[1], "u8");
  bool u16 = !strcmp(argv[1], "u16");
  bool f32 = !strcmp(argv[1], "f32");
  CHECK(qwen || xgc || !strcmp(argv[1], "miranda") || ((u8 || u16 || f32) && argc >= 6));
  int ts = u8 ? 1 : qwen || u16 ? 2 : f32 ? 4 : 8;
  int block = qwen ? 32 * 18944 * 2 : xgc ? 65536 : 64512;
  int chunk = block * (qwen ? 8 : 16);
  if (argc >= 6) {
    long kib = strtol(argv[5], NULL, 10);
    CHECK(kib > 0 && kib <= 1024 * 1024);
    chunk = (int)kib * 1024;
    block = 0;
  }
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
  trial cases[2 * 3 * 2 * COUNT];
  int n = 0;
  if (adapt2) {
    for (int level = 1; level <= 9; ++level) {
      cases[n++] = (trial){BLOSC_CODEC_ADAPT2, level, 0, AUTO};
    }
  }
  else {
    for (int c = 0; c < 2; ++c)
      for (int level = 1; level <= 9; level += 4)
        for (int split = 0; split < 2; ++split)
          for (int p = 0; p < COUNT; ++p) {
            if (auto_only) {
              if (split || p != AUTO) continue;
            }
            else if (select_layout) {
              if (split || (p != SHUFFLE && p != DELTA && p != BIT && p != ADAPT && p != AUTO)) continue;
            }
            else if (p == AUTO) continue;
            cases[n++] = (trial){c ? BLOSC_LZ4 : BLOSC_BLOSCLZ, level, split, p};
          }
  }
  srand(atoi(argv[4]));
  blosc2_init();
  printf("data,threads,codec,level,split,pipeline,bytes,stored,ratio,encode,decode,encoded,delta_tags,copy_chunks,chunk,block%s\n", select_layout ? ",bit_tags" : "");
  while (n > 0) {
    int i = rand() % n;
    measure(argv[1], atoi(argv[3]), ts, block, chunk, size,
            data, output, buf, lengths, cases[i], select_layout);
    cases[i] = cases[--n];
  }
  blosc2_destroy();
  free(lengths);
  free(data);
  free(output);
  free(buf);
  return 0;
}
