/* Experimental unsplit adaptive codec. BSD 3-Clause (see LICENSE.txt). */
#if defined(USING_CMAKE)
#include "config.h"
#endif
#include "adapt2.h"
#include "adapt1.h"
#include "blosclz.h"
#include "blosc-private.h"
#include "shuffle.h"
#include <string.h>

// Four short windows avoid classifying a whole plane from a single run.
typedef struct {
  int symbols, zeros, repeats;
} sample_stats;

static sample_stats sample_bytes(const uint8_t* src, int len) {
  sample_stats stats = {0};
  uint8_t seen[256] = {0};
  for (int j = 0; j < 4; ++j) {
    const uint8_t* p = src + j * (len / 4);
    for (int i = 0; i < 64; ++i) {
      stats.symbols += !seen[p[i]];
      seen[p[i]] = 1;
      stats.zeros += p[i] == 0;
      stats.repeats += i && p[i] == p[i - 1];
    }
  }
  return stats;
}

static int palette_bits(int count) {
  return count <= 2 ? 1 : count <= 4 ? 2 : 4;
}

static int pack_palette(const uint8_t* src, int len, uint8_t* out, int cap) {
  uint8_t map[256];
  memset(map, 255, sizeof(map));
  int count = 0;
  for (int i = 0; i < len; ++i) {
    if (map[src[i]] == 255) {
      if (count == 16 || count + 2 > cap) return 0;
      out[1 + count] = src[i];
      map[src[i]] = (uint8_t)count++;
    }
  }
  int bits = palette_bits(count);
  int per_byte = 8 / bits;
  int pos = 1 + count;
  if ((len - 1) / per_byte + 1 > cap - pos) return 0;
  out[0] = (uint8_t)count;
  for (int i = 0; i < len;) {
    unsigned packed = 0;
    for (int shift = 0; shift < 8 && i < len; shift += bits) {
      packed |= (unsigned)map[src[i++]] << shift;
    }
    out[pos++] = (uint8_t)packed;
  }
  return pos;
}

static int unpack_palette(const uint8_t* src, int size, uint8_t* out, int len) {
  int count = src[0];
  if (count < 1 || count > 16) return 0;
  int bits = palette_bits(count);
  int per_byte = 8 / bits;
  if (size != 2 + count + (len - 1) / per_byte) return 0;
  const uint8_t* indices = src + 1 + count;
  for (int i = 0; i < len; ++i) {
    int index = (indices[i / per_byte] >> (bits * (i % per_byte))) & ((1 << bits) - 1);
    if (index >= count) return 0;
    out[i] = src[1 + index];
  }
  return len;
}

// Each nonzero is preceded by its zero gap. Trailing zeros are implicit.
static int pack_sparse(const uint8_t* src, int len, uint8_t* out, int cap) {
  int pos = 0, gap = 0;
  for (int i = 0; i < len; ++i) {
    if (src[i] == 0) {
      ++gap;
      continue;
    }
    if (gap / 255 + 2 > cap - pos) return 0;
    while (gap >= 255) {
      out[pos++] = 255;
      gap -= 255;
    }
    out[pos++] = (uint8_t)gap;
    out[pos++] = src[i];
    gap = 0;
  }
  return pos;
}

static int unpack_sparse(const uint8_t* src, int size, uint8_t* out, int len) {
  int pos = 0, i = 0;
  memset(out, 0, len);
  while (i < size) {
    unsigned gap;
    do {
      if (i == size) return 0;
      gap = src[i++];
      if (gap >= (unsigned)(len - pos)) return 0;
      pos += (int)gap;
    } while (gap == 255);
    if (i == size || !src[i]) return 0;
    out[pos++] = src[i++];
  }
  return len;
}

// Four interleaved rANS states, 12-bit probabilities and little-endian 16-bit refills.
enum {
  RANS_BITS = 12, RANS_SCALE = 1 << RANS_BITS, RANS_MIN = 1 << 15,
  RANS_RECIP_BITS = 31 + RANS_BITS
};

typedef struct {
  uint64_t reciprocal;
  uint32_t threshold;
  uint16_t start, complement;
} rans_symbol;

static inline uint32_t rans_put(uint32_t x, const rans_symbol* sym, uint8_t* out, int* end) {
  // Only advance the output pointer if the state needs to emit this word.
  bool emit = x >= sym->threshold;
  out[*end - 2] = (uint8_t)x;
  out[*end - 1] = (uint8_t)(x >> 8);
  *end -= 2 * emit;
  x = emit ? x >> 16 : x;
  uint32_t q = (uint32_t)((x * sym->reciprocal) >> RANS_RECIP_BITS);
  return x + sym->start + q * sym->complement;
}

static int rans_encode(const uint8_t* src, int len, uint8_t* out, int cap) {
  // Separate counters avoid serial increments on repeated symbols.
  uint32_t hist[4][256] = {0};
  int k = 0;
  for (; k <= len - 4; k += 4) {
    ++hist[0][src[k]];
    ++hist[1][src[k + 1]];
    ++hist[2][src[k + 2]];
    ++hist[3][src[k + 3]];
  }
  for (; k < len; ++k) ++hist[0][src[k]];
  int count = 0;
  for (int b = 0; b < 256; ++b) {
    hist[0][b] += hist[1][b] + hist[2][b] + hist[3][b];
    count += hist[0][b] != 0;
  }
  int header = 1 + 3 * count + 16;
  if (count < 2 || cap < header) return 0;
  out[0] = (uint8_t)(count - 1);
  rans_symbol table[256];
  uint32_t sum = 0, base = 0, symbols = 0;
  int pos = 1;
  for (int b = 0; b < 256; ++b) {
    if (!hist[0][b]) continue;
    // Reserve one slot per symbol, then distribute the rest by cumulative count.
    uint32_t start = base;
    sum += hist[0][b];
    ++symbols;
    base = (uint32_t)((uint64_t)sum * (RANS_SCALE - count) / len) + symbols;
    uint32_t f = base - start;
    table[b].start = (uint16_t)start;
    table[b].complement = (uint16_t)(RANS_SCALE - f);
    table[b].threshold = f * ((RANS_MIN / RANS_SCALE) << 16);
    // After renormalization x < f * 2^19 < 2^31, so the product fits in 64 bits.
    // Rounding up the reciprocal adds < 2^-12 to x/f, less than one step of 1/f.
    table[b].reciprocal = ((UINT64_C(1) << RANS_RECIP_BITS) + f - 1) / f;
    out[pos++] = (uint8_t)b;
    out[pos++] = (uint8_t)f;
    out[pos++] = (uint8_t)(f >> 8);
  }

  uint32_t state[4] = {RANS_MIN, RANS_MIN, RANS_MIN, RANS_MIN};
  int end = cap;
  // Start at the end so each full group uses states 3, 2, 1, 0 in that order.
  int i = len;
  while (i & 3) {
    --i;
    state[i & 3] = rans_put(state[i & 3], &table[src[i]], out, &end);
  }
  // The reserved state space (16 bytes) covers a group of four speculative
  // writes (8 bytes), so one capacity check per group suffices.
  if (end < header) return 0;
  while (i > 0) {
    i -= 4;
    for (int j = 3; j >= 0; --j) {
      state[j] = rans_put(state[j], &table[src[i + j]], out, &end);
    }
    if (end < header) return 0;
  }
  for (int j = 0; j < 4; ++j) _sw32(out + pos + 4 * j, (int32_t)state[j]);
  memmove(out + header, out + end, cap - end);
  return header + (cap - end);
}

// On x86-64 the smaller table wins, especially when two threads share L1.
#if defined(__x86_64__) || defined(_M_X64)
typedef uint32_t rans_slot;
#else
typedef uint64_t rans_slot;
#endif
enum { RANS_EARLY_REFILL = sizeof(rans_slot) == 8 };

// Each entry holds frequency (12 bits), range offset (12) and byte (8).
static inline uint32_t rans_step(uint32_t x, uint64_t slot, uint8_t* out) {
  uint32_t entry = RANS_EARLY_REFILL ? (uint32_t)(slot >> 32) : (uint32_t)slot;
  *out = (uint8_t)entry;
  return (x >> RANS_BITS) * (entry >> 20) + ((entry >> 8) & (RANS_SCALE - 1));
}

static int rans_decode(const uint8_t* src, int size, uint8_t* out, int len) {
  int count = 1 + src[0];
  int pos = 1 + 3 * count;
  if (count < 2 || size < pos + 16) return 0;
  rans_slot table[RANS_SCALE];
  int sum = 0;
  for (int j = 1; j < pos; j += 3) {
    int f = src[j + 1] | (src[j + 2] << 8);
    if (!f || f >= RANS_SCALE || f > RANS_SCALE - sum || (j > 1 && src[j] <= src[j - 3])) return 0;
    // The next state q*f + i needs a refill when q < ceil((RANS_MIN - i) / f).
    // Wide slots store this threshold in the low half to test before the multiply finishes.
    uint32_t cutoff = RANS_MIN / f;
    int extra = RANS_MIN % f;
    for (int i = 0; i < f; ++i) {
      uint32_t threshold = (cutoff + (i < extra)) << RANS_BITS;
      uint32_t entry = ((uint32_t)f << 20) | (i << 8) | src[j];
      table[sum + i] = RANS_EARLY_REFILL ? ((uint64_t)entry << 32) | threshold : entry;
    }
    sum += f;
  }
  if (sum != RANS_SCALE) return 0;

  uint32_t state[4];
  for (int i = 0; i < 4; ++i, pos += 4) {
    state[i] = (uint32_t)sw32_(src + pos);
    if (state[i] < RANS_MIN || state[i] >= (RANS_MIN * 65536U)) return 0;
  }

  int i = 0;
  // Each state can consume at most one 16-bit word per symbol.
  for (; i <= len - 4 && size - pos >= 8; i += 4) {
    uint64_t words;
    from_little(&words, src + pos, sizeof(words));
    unsigned early[4];
    for (int j = 0; j < 4; ++j) {
      uint32_t x = state[j];
      rans_slot slot = table[x & (RANS_SCALE - 1)];
      state[j] = rans_step(x, slot, out + i + j);
      if (RANS_EARLY_REFILL) early[j] = x < (uint32_t)slot;
    }
    // Consume words in lane order, skipping states that need no refill.
    for (int j = 0; j < 4; ++j) {
      uint32_t x = state[j];
      unsigned refill = RANS_EARLY_REFILL ? early[j] : x < RANS_MIN;
      uint32_t next = (x << 16) | (uint16_t)words;
      words >>= 16 * refill;
      pos += 2 * refill;
      state[j] = refill ? next : x;
    }
  }
  // Finish without reading beyond the plane, including partial groups.
  for (; i < len; ++i) {
    uint32_t x = state[i & 3];
    x = rans_step(x, table[x & (RANS_SCALE - 1)], out + i);
    if (x < RANS_MIN) {
      if (size - pos < 2) return 0;
      x = (x << 16) | src[pos] | (src[pos + 1] << 8);
      pos += 2;
    }
    state[i & 3] = x;
  }
  for (int i = 0; i < 4; ++i) {
    if (state[i] != RANS_MIN) return 0;
  }
  return pos == size ? len : 0;
}

// A plane has a mode byte and a little-endian 24-bit payload size.
enum { PLANE_RAW, PLANE_LZ, PLANE_RANS };

static int pack_planes(const uint8_t* src, int stride, int planes, uint8_t* out, int cap,
                       blosclz_state* state) {
  int pos = 0;
  for (int p = 0; p < planes; ++p, src += stride) {
    if (cap - pos <= 4) return 0;
    uint8_t* header = out + pos;
    pos += 4;
    int space = cap - pos < stride ? cap - pos : stride;
    sample_stats stats = sample_bytes(src, stride);
    // Entropy coding targets skewed bytes without long runs.
    bool entropy = stats.symbols >= 2 && stats.symbols < 135 && stats.repeats < 220;
    int n = entropy ? rans_encode(src, stride, out + pos, space) :
                      blosc2lz_compress(src, stride, out + pos, space, state);
    header[0] = entropy ? PLANE_RANS : PLANE_LZ;
    if (!n || n == stride) {
      if (space < stride) return 0;
      header[0] = PLANE_RAW;
      n = stride;
      memcpy(out + pos, src, stride);
    }
    header[1] = (uint8_t)n;
    header[2] = (uint8_t)(n >> 8);
    header[3] = (uint8_t)(n >> 16);
    pos += n;
  }
  return pos;
}

static int unpack_planes(const uint8_t* src, int size, uint8_t* out, int len, int planes) {
  if (len % planes) return 0;
  int stride = len / planes;
  for (int p = 0; p < planes; ++p, out += stride) {
    if (size < 4) return 0;
    int mode = src[0], n = src[1] | (src[2] << 8) | (src[3] << 16);
    src += 4;
    size -= 4;
    if (!n || n > size || n > stride) return 0;
    switch (mode) {
      case PLANE_RAW:
        if (n != stride) return 0;
        memcpy(out, src, stride);
        break;
      case PLANE_LZ:
        if (blosc2lz_decompress(src, n, out, stride) != stride) return 0;
        break;
      case PLANE_RANS:
        if (rans_decode(src, n, out, stride) != stride) return 0;
        break;
      default:
        return 0;
    }
    src += n;
    size -= n;
  }
  return size == 0 ? len : 0;
}

int adapt2_compress(struct thread_context* worker, const uint8_t* src, const uint8_t* filtered,
                    int len, uint8_t* dest, int cap, uint8_t* tmp, uint8_t* scratch) {
  int level = worker->parent_context->clevel;
  int typesize = worker->parent_context->typesize;
  uint8_t tag = dest[0];  // The shared filter pass already recorded the layout.
  int layout = tag & 3;
  if (!worker->blosclz_state) worker->blosclz_state = calloc(1, sizeof(blosclz_state));
  blosclz_state* state = worker->blosclz_state;
  if (!state) return BLOSC2_ERROR_MEMORY_ALLOC;

  // The actual LZ result limits the work and the byte budget of later attempts.
  int best = blosc2lz_compress(filtered, len, dest + 1, cap - 1, state);
  dest[0] = (uint8_t)((ADAPT2_BLOSC2LZ << 3) | (tag & 7));
  uint8_t* candidate = worker->tmp4;
  if (level >= 7 && typesize == 1 && len >= 256) {
    // Probe original bytes before differencing turns isolated values into pairs.
    sample_stats stats = sample_bytes(src, len);
    int budget = best ? best - 1 : cap - 1;
    int mode = 0, n = 0;
    if (stats.zeros >= 205) {
      mode = ADAPT2_SPARSE;
      n = pack_sparse(src, len, candidate, budget);
    }
    else if (stats.symbols <= 16) {
      mode = ADAPT2_PALETTE;
      n = pack_palette(src, len, candidate, budget);
    }
    if (n) {
      dest[0] = (uint8_t)(mode << 3);
      memcpy(dest + 1, candidate, n);
      best = n;
    }
  }

  // At level 8 retry weak LZ results. At 9 stop once LZ already achieves 4x.
  int stride = len / typesize;
  if (level >= 8 && stride >= 256 && stride < (1 << 24) && len % typesize == 0 &&
      (!best || best > (level == 8 ? len - len / 4 : len / 4))) {
    if (layout == BLOSC_BITSHUFFLE) {
      layout = typesize == 1 ? BLOSC_NOSHUFFLE : BLOSC_SHUFFLE;
      if (typesize > 1 && blosc2_shuffle(typesize, len, src, tmp) != len) {
        return BLOSC2_ERROR_FILTER_PIPELINE;
      }
      filtered = adapt1_filter(typesize == 1 ? src : tmp, len, typesize, 9,
                               BLOSC_ADAPT1_AUTO_SHUFFLE, layout, scratch, &tag);
    }
    int n = pack_planes(filtered, stride, typesize, candidate, best ? best - 1 : cap - 1, state);
    if (n) {
      dest[0] = (uint8_t)((ADAPT2_PLANES << 3) | (tag & 7));
      memcpy(dest + 1, candidate, n);
      best = n;
    }
  }
  return best ? best + 1 : 0;
}

int adapt2_decode_payload(uint8_t tag, const uint8_t* src, int size, uint8_t* dest, int len, int typesize) {
  if (size <= 0 || len <= 0 || typesize <= 0) return 0;
  switch (tag >> 3) {
    case ADAPT2_BLOSC2LZ:
      return blosc2lz_decompress(src, size, dest, len);
    case ADAPT2_PALETTE:
      if (typesize != 1 || (tag & 7)) return 0;
      return unpack_palette(src, size, dest, len);
    case ADAPT2_SPARSE:
      if (typesize != 1 || (tag & 7)) return 0;
      return unpack_sparse(src, size, dest, len);
    case ADAPT2_PLANES:
      if ((tag & 3) == BLOSC_BITSHUFFLE) return 0;
      return unpack_planes(src, size, dest, len, typesize);
    default:
      return 0;
  }
}
