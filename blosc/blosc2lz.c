/* Blosc2LZ adaptive block codec. BSD 3-Clause (see LICENSE.txt). */
#if defined(USING_CMAKE)
#include "config.h"
#endif
#include "blosc2lz.h"
#include "../plugins/filters/bytedelta/bytedelta.h"
#include "blosclz.h"
#include "blosc-private.h"
#include "shuffle.h"
#include <string.h>
#if defined(__aarch64__) && defined(__AARCH64EL__)
#include <arm_neon.h>
enum { MASK_BITS_PER_BYTE = 4 };
#else
#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#endif
enum { MASK_BITS_PER_BYTE = 1 };
#endif

enum { SHUFFLE_MASK = 3, DELTA_FLAG = 4, CODEC_SHIFT = 3, RESERVED_MASK = 0xc0 };

int blosc2lz_choose_shuffle(const uint8_t* src, int len, int typesize, int clevel) {
  // Sample 64 elements. Constant bytes are already cheap after byte shuffle.
  // Count the extra constant bits that only bitshuffle can isolate.
  int plain = typesize == 1 ? BLOSC_NOSHUFFLE : BLOSC_SHUFFLE;
  if (len < 64 * typesize) {
    return plain;
  }
  int stable = 0, repeated = 0;
  bool keep_bits = false;
  unsigned steps = 0;
  for (int p = 0; p < typesize; ++p) {
    uint8_t prev = src[p];
    unsigned varying = 0;
    int same = 0;
    for (int i = 1; i < 64; ++i) {
      uint8_t cur = src[i * typesize + p];
      same += cur == prev;
      varying |= cur ^ prev;
      steps |= (uint8_t)(cur - prev);
      prev = cur;
    }
    // At most five changes in 63 pairs leave long runs of zero byte deltas.
    bool repetitive = same >= 58;
    repeated += repetitive;
    // Preserve stable bits in busy planes even when other bytes are padding.
    keep_bits |= !repetitive && varying != 0xff;
    if (varying) {
      for (unsigned bits = varying ^ 255u; bits; bits &= bits - 1) {
        ++stable;
      }
    }
  }
  // Higher levels require three quarters of the planes to repeat before preferring bytes.
  int quarters = clevel <= 3 ? 2 : 3;
  if (!keep_bits && 4 * repeated >= quarters * typesize) {
    return plain;
  }
  // Small nonnegative increments across all planes favor ByteDelta.
  // Otherwise require at least one such bit per 32 input bits.
  return steps > 3 && stable * 4 >= typesize ? BLOSC_BITSHUFFLE : plain;
}

/* Materialize only the requested bit plane, in bitshuffle's packing order. */
static inline void pack_plane(const uint8_t* src, uint8_t* dst, int n, int ts, int shift) {
  for (int i = 0; i < n; ++i) {
    unsigned bits = 0;
    for (int j = 0; j < 8; ++j) {
      bits |= ((src[(8 * i + j) * ts] >> shift) & 1u) << j;
    }
    dst[i] = (uint8_t)bits;
  }
}

static inline bool reject_bitplanes(const uint8_t* src, int len, int ts, int clevel, uint8_t* scratch) {
  pack_plane(src, scratch, BLOSCLZ_PROBE_HEAD, ts, 0);
  if (blosclz_probe_passes(scratch, BLOSCLZ_PROBE_HEAD, clevel)) {
    return false;
  }
  const uint8_t* tail = src + len - 8 * BLOSCLZ_PROBE_TAIL * ts;
  pack_plane(tail + ts - 1, scratch, BLOSCLZ_PROBE_TAIL, ts, 7);
  return !blosclz_probe_passes(scratch, BLOSCLZ_PROBE_TAIL, clevel);
}

bool blosc2lz_skip_bitshuffle(const uint8_t* src, int len, int typesize, int clevel,
                             uint8_t* scratch) {
  /* Only BloscLZ below level 9 probes. Both windows must fit within
   * single planes, with no trailing unshuffled elements. */
  if (clevel >= 9 ||
      (typesize != 2 && typesize != 4 && typesize != 8) ||
      len < 8 * BLOSCLZ_PROBE_HEAD * typesize || len % (8 * typesize) != 0) {
    return false;
  }

  /* Avoid a second probe on likely matches. Preview only if the outer
   * bits change at least eight times in 64 elements at each end. */
  int first = 0, last = 0;
  for (int i = 0; i < 63 * typesize; i += typesize) {
    first += (src[i] ^ src[i + typesize]) & 1;
    last += (src[len - 1 - i] ^ src[len - 1 - i - typesize]) >> 7;
  }
  if (first < 8 || last < 8) {
    return false;
  }
  // Constant strides let the compiler vectorize the bit gathers.
  switch (typesize) {
    case 2: return reject_bitplanes(src, len, 2, clevel, scratch);
    case 4: return reject_bitplanes(src, len, 4, clevel, scratch);
    default: return reject_bitplanes(src, len, 8, clevel, scratch);
  }
}

/* Count zero deltas without materializing the sample. Each plane starts
 * with a predictor of zero. Unsplit blocks share the budget across planes. */
static bool sense_delta(const uint8_t* src, int len, int planes, int clevel) {
  int budget = clevel <= 3 ? 256 : clevel <= 6 ? 512 : 1024;
  int stride = len / planes;
  int sample = (len < budget ? len : budget) / planes;
  if (sample < 2) {
    return false;
  }
  int zeros = 0;
  for (int p = 0; p < planes; ++p, src += stride) {
    zeros += src[0] == 0;
    for (int i = 1; i < sample; ++i) {
      zeros += src[i] == src[i - 1];
    }
  }
  return zeros * 8 >= sample * planes;
}

static const uint8_t* filter_bytes(const uint8_t* src, int len, int typesize, int clevel,
                                   int layout, uint8_t* tmp, uint8_t* tag) {
  *tag = (uint8_t)layout;
  if (layout == BLOSC_BITSHUFFLE || !sense_delta(src, len, typesize, clevel)) return src;
  *tag |= DELTA_FLAG;
  bytedelta_forward(src, tmp, len, (uint8_t)typesize, NULL, 0);
  return tmp;
}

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

// A NEON narrowing shift leaves one nibble per source byte. SSE2 gives one bit.
static inline uint64_t nonzero_mask(const uint8_t* src, int n) {
  if (n == 16) {
#if defined(__aarch64__) && defined(__AARCH64EL__)
    uint8x16_t x = vld1q_u8(src);
    uint8x8_t m = vshrn_n_u16(vreinterpretq_u16_u8(vtstq_u8(x, x)), 4);
    return vget_lane_u64(vreinterpret_u64_u8(m), 0) & UINT64_C(0x1111111111111111);
#elif defined(__SSE2__) || defined(_M_X64)
    __m128i x = _mm_loadu_si128((const __m128i*)src);
    return (uint16_t)~_mm_movemask_epi8(_mm_cmpeq_epi8(x, _mm_setzero_si128()));
#endif
  }
  uint64_t mask = 0;
  for (int i = 0; i < n; ++i) {
    mask |= (uint64_t)(src[i] != 0) << (MASK_BITS_PER_BYTE * i);
  }
  return mask;
}

// Unsigned pairs store a gap and a value. Signed steps fold +1 or -1 into
// the gap byte and escape other values. With nvalues, write values separately
// at out + cap and return the gap byte count. Both streams share the budget.
static inline int pack_gaps(const uint8_t* src, int len, uint8_t* out, int cap, bool steps,
                            int* nvalues) {
  int pos = 0, start = 0, span = steps ? 127 : 255;
  uint8_t* values = nvalues ? out + cap : NULL;
  int count = 0;
  for (int off = 0; off < len;) {
    int width = len - off < 16 ? len - off : 16;
    uint64_t bits = nonzero_mask(src + off, width);
    while (bits) {
#if defined(__GNUC__) || defined(__clang__)
      int bit = __builtin_ctzll(bits);
#else
      int bit = 0;
      while (!(bits & (UINT64_C(1) << bit))) ++bit;
#endif
      int i = off + bit / MASK_BITS_PER_BYTE;
      bits &= bits - 1;
      int gap = i - start;
      start = i + 1;
      uint8_t x = src[i];
      while (gap >= span) {
        if (pos == cap) return 0;
        out[pos++] = steps ? 0 : 255;
        gap -= span;
      }
      if (steps && (x == 1 || x == 255)) {
        if (pos == cap) return 0;
        out[pos++] = (uint8_t)(2 * gap + 1 + (x == 255));
      }
      else {
        if (cap - pos < (steps ? 3 : 2)) return 0;
        if (steps) out[pos++] = 255;
        out[pos++] = (uint8_t)gap;
        if (nvalues) {
          values[count++] = x;
          --cap;
        }
        else {
          out[pos++] = x;
        }
      }
    }
    off += width;
  }
  if (nvalues) *nvalues = count;
  return pos;
}

// Separating positions from values exposes repeated label transitions even
// when adjacent rows have different run lengths. Equal lengths mean raw data.
static int store_sparse_stream(const uint8_t* src, int len, uint8_t* out, blosclz_state* state) {
  int n = len >= 16 ? blosclz_compress_extended(9, src, len, out, len - 1, state) : 0;
  if (n > 0) return n;
  memcpy(out, src, len);
  return len;
}

enum { SEPARATED_HEADER = 6 };

// Each half of the workspace can hold limit bytes. The destination needs
// room for the original pairs plus the header, even if neither stream shrinks.
static int pack_separated(const uint8_t* src, int len, int limit, uint8_t* workspace,
                          uint8_t* out, blosclz_state* state, bool early) {
  int nvalues = 0;
  int ngaps = pack_gaps(src, len, workspace, limit, false, &nvalues);
  int raw = ngaps + nvalues;
  if (!nvalues || ngaps > UINT16_MAX || raw < 64) return 0;
  // Skipping full-block LZ requires both sparse input and a clear saving.
  if (early && raw > len / 6) return 0;

  uint8_t* payload = out + SEPARATED_HEADER;
  int stored = store_sparse_stream(workspace, ngaps, payload, state);
  int size = SEPARATED_HEADER + stored +
             store_sparse_stream(workspace + limit, nvalues, payload + stored, state);
  if (size >= raw || (early && size > raw - raw / 8)) return 0;

  // Three little-endian lengths. The remaining bytes hold the value stream.
  out[0] = (uint8_t)ngaps;
  out[1] = (uint8_t)(ngaps >> 8);
  out[2] = (uint8_t)nvalues;
  out[3] = (uint8_t)(nvalues >> 8);
  out[4] = (uint8_t)stored;
  out[5] = (uint8_t)(stored >> 8);
  return size;
}

static const uint8_t* read_sparse_stream(const uint8_t* src, int size, uint8_t* tmp, int len) {
  if (size == len) return src;
  if (size > len || blosclz_decompress_extended(src, size, tmp, len) != len) return NULL;
  return tmp;
}

static inline bool has_zero_byte(uint32_t x) {
  return ((x - 0x01010101u) & ~x & 0x80808080u) != 0;
}

static int unpack_separated(const uint8_t* src, int size, uint8_t* out, int len, uint8_t* tmp) {
  if (size <= SEPARATED_HEADER || !tmp || tmp == out) return 0;
  int ngaps = src[0] | (src[1] << 8);
  int nvalues = src[2] | (src[3] << 8);
  int stored = src[4] | (src[5] << 8);
  if (!nvalues || nvalues > ngaps || ngaps + nvalues > len || size >= ngaps + nvalues ||
      !stored || stored >= size - SEPARATED_HEADER) return 0;
  src += SEPARATED_HEADER;
  const uint8_t* gaps = read_sparse_stream(src, stored, tmp, ngaps);
  const uint8_t* values = read_sparse_stream(src + stored, size - SEPARATED_HEADER - stored,
                                              tmp + ngaps, nvalues);
  if (!gaps || !values) return 0;

  memset(out, 0, len);
  int pos = 0;
  // Reserve one terminating gap byte per remaining value. Only a 255
  // continuation may consume an extra byte.
  int extra = ngaps - nvalues;
  while (nvalues > 0) {
    if (nvalues >= 4) {
      uint32_t g, v;
      memcpy(&g, gaps, sizeof(g));
      if (!has_zero_byte(~g)) {
        // Four ordinary gaps need only one bounds check.
        memcpy(&v, values, sizeof(v));
        int a = gaps[0], b = a + 1 + gaps[1], c = b + 1 + gaps[2], d = c + 1 + gaps[3];
        if (has_zero_byte(v) || d >= len - pos) return 0;
        out[pos + a] = values[0];
        out[pos + b] = values[1];
        out[pos + c] = values[2];
        out[pos + d] = values[3];
        pos += d + 1;
        gaps += 4;
        values += 4;
        nvalues -= 4;
        continue;
      }
    }
    int gap = *gaps++;
    if (gap >= len - pos) return 0;
    pos += gap;
    if (gap == 255) {
      if (!extra) return 0;
      --extra;
      continue;
    }
    if (!*values) return 0;
    out[pos++] = *values++;
    --nvalues;
  }
  return extra == 0 ? len : 0;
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

// Signed sparse gaps. A zero byte continues a gap, 255 escapes other values.
static int unpack_steps(const uint8_t* src, int size, uint8_t* out, int len) {
  memset(out, 0, len);
  int pos = 0;
  for (int i = 0; i < size;) {
    unsigned code = src[i++];
    if (!code) {
      if (len - pos <= 127 || i == size) return 0;
      pos += 127;
      continue;
    }
    int gap;
    uint8_t x;
    if (code == 255) {
      if (size - i < 2) return 0;
      gap = src[i++];
      x = src[i++];
      if (gap >= 127 || x == 0) return 0;
    }
    else {
      gap = (code - 1) >> 1;
      x = code & 1 ? 1 : 255;
    }
    if (gap >= len - pos) return 0;
    pos += gap;
    out[pos++] = x;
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
enum { PLANE_RAW, PLANE_LZ, PLANE_RANS, PLANE_STEPS };

static int pack_planes(const uint8_t* src, int stride, int planes, uint8_t* out, int cap,
                       blosclz_state* state, uint8_t* trial) {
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
                      blosclz_compress_extended(9, src, stride, out + pos, space, state);
    header[0] = entropy ? PLANE_RANS : PLANE_LZ;
    // Sparse planes can beat either encoder. Only keep a strictly smaller payload.
    if (stats.zeros >= 224 && stats.zeros < 256 && (!n || n > stride / 128)) {
      int m = pack_gaps(src, stride, trial, n ? n - 1 : space, true, NULL);
      if (m) {
        memcpy(out + pos, trial, m);
        n = m;
        header[0] = PLANE_STEPS;
      }
    }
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
        if (blosclz_decompress_extended(src, n, out, stride) != stride) return 0;
        break;
      case PLANE_STEPS:
        if (unpack_steps(src, n, out, stride) != stride) return 0;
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

// Compare adjacent elements before transposing. Isolated nonzeros can turn
// into two changes, so also count the cost without ByteDelta.
static bool probe_sparse(const uint8_t* src, int stride, int typesize, bool* delta) {
  enum { SAMPLE_WINDOWS = 4, PAIRS_PER_WINDOW = 31 };
  int changes = 0, nonzero = 0;
  for (int j = 0; j < SAMPLE_WINDOWS; ++j) {
    const uint8_t* q = src + j * (stride / SAMPLE_WINDOWS) * typesize;
    for (int i = 0; i < PAIRS_PER_WINDOW * typesize; ++i) {
      changes += q[i] != q[i + typesize];
      nonzero += q[i] != 0;
    }
  }
  *delta = changes <= nonzero;
  // Two bytes per event must fit in roughly a quarter of the input.
  return (*delta ? changes : nonzero) * 8 <= SAMPLE_WINDOWS * PAIRS_PER_WINDOW * typesize;
}

// Allow raw pairs up to a quarter of a block even when the final payload
// must be smaller. The second half of tmp4 holds the trial if LZ already
// occupies dest or the caller supplied an exact-size output buffer.
static int try_separated(struct thread_context* worker, const uint8_t* src, int len,
                         uint8_t* dest, int budget, uint8_t tag, bool early) {
  int limit = len / 4;
  uint8_t* workspace = worker->tmp4;
  uint8_t* trial = early && budget >= limit + SEPARATED_HEADER ? dest + 1 : workspace + len / 2;
  int n = pack_separated(src, len, limit, workspace, trial, worker->blosclz_state, early);
  if (!n || n > budget) return 0;
  dest[0] = (uint8_t)((BLOSC2LZ_SEPARATED << CODEC_SHIFT) | tag);
  if (trial != dest + 1) memcpy(dest + 1, trial, n);
  return n + 1;
}

// Probe original bytes before differencing turns isolated values into pairs.
static int pack_byte_candidate(struct thread_context* worker, const uint8_t* src, int len,
                               uint8_t* workspace, int budget, bool have_best, int* mode) {
  sample_stats stats = sample_bytes(src, len);
  uint8_t* candidate = worker->tmp4;
  if (stats.zeros >= 205) {
    if (worker->parent_context->clevel >= 8) {
      // If LZ didn't fit, the raw pairs can exceed the final output budget.
      int limit = have_best && budget < len / 2 ? budget : len / 2;
      int n = pack_separated(src, len, limit, workspace, candidate, worker->blosclz_state, false);
      if (n && n <= budget) {
        *mode = BLOSC2LZ_SEPARATED;
        return n;
      }
    }
    *mode = BLOSC2LZ_SPARSE;
    return pack_gaps(src, len, candidate, budget, false, NULL);
  }
  if (stats.symbols <= 16) {
    *mode = BLOSC2LZ_PALETTE;
    return pack_palette(src, len, candidate, budget);
  }
  return 0;
}

// The first pass may already have produced byte deltas in scratch.
static int try_sparse_planes(struct thread_context* worker, const uint8_t* shuffled, int len,
                             uint8_t* scratch, uint8_t* dest, int budget, uint8_t tag, bool delta) {
  const uint8_t* bytes = shuffled;
  if (delta) {
    if (!(tag & DELTA_FLAG)) {
      bytedelta_forward(shuffled, scratch, len, (uint8_t)worker->parent_context->typesize, NULL, 0);
    }
    bytes = scratch;
  }
  uint8_t sparse_tag = BLOSC_SHUFFLE | (delta ? DELTA_FLAG : 0);
  if (worker->parent_context->clevel >= 8) {
    int n = try_separated(worker, bytes, len, dest, budget, sparse_tag, false);
    if (n) return n;
  }
  int n = pack_gaps(bytes, len, worker->tmp4, budget, false, NULL);
  if (!n) return 0;
  dest[0] = (uint8_t)((BLOSC2LZ_SPARSE << CODEC_SHIFT) | sparse_tag);
  memcpy(dest + 1, worker->tmp4, n);
  return n + 1;
}

int blosc2lz_compress(struct thread_context* worker, const uint8_t* src, int len,
                      uint8_t* dest, int cap, uint8_t* tmp, uint8_t* scratch) {
  if (cap <= 1) return 0;
  int level = worker->parent_context->clevel;
  int typesize = worker->parent_context->typesize;
  int inner = level < 5 ? 2 * level - 1 : 9;
  int probe = level >= 6 ? 9 : level;
  int layout = blosc2lz_choose_shuffle(src, len, typesize, probe);
  if (layout == BLOSC_BITSHUFFLE && blosc2lz_skip_bitshuffle(src, len, typesize, inner, scratch)) {
    return 0;
  }

  // Keep src intact for retries. tmp holds the shuffle and scratch holds any
  // byte deltas. Build alternatives in tmp4 so dest keeps the best result.
  const uint8_t* transposed = src;
  if (layout != BLOSC_NOSHUFFLE) {
    int n = layout == BLOSC_SHUFFLE ? blosc2_shuffle(typesize, len, src, tmp) :
            bitshuffle(typesize, len, src, tmp, scratch);
    if (n != len) return BLOSC2_ERROR_FILTER_PIPELINE;
    transposed = tmp;
  }
  uint8_t tag;
  const uint8_t* filtered = filter_bytes(transposed, len, typesize, probe, layout, scratch, &tag);
  blosclz_state* state = blosclz_get_state(worker);
  if (!state) return BLOSC2_ERROR_MEMORY_ALLOC;

  // Only try an early exit when the desired byte layout is already available.
  int stride = len / typesize;
  bool delta = false;
  bool sampled = level >= 8 && stride >= 256 && len % typesize == 0 &&
                 (typesize == 1 ? tag == DELTA_FLAG : layout == BLOSC_SHUFFLE);
  bool sparse = sampled && probe_sparse(src, stride, typesize, &delta);
  if (sparse && (delta ? (tag & DELTA_FLAG) != 0 : typesize > 1)) {
    int n = try_separated(worker, delta ? filtered : tmp, len, dest, cap - 1,
                          delta ? tag : BLOSC_SHUFFLE, true);
    if (n) return n;
  }

  // The actual LZ result limits the work and the byte budget of later attempts.
  int best = blosclz_compress_extended(inner, filtered, len, dest + 1, cap - 1, state);
  dest[0] = (uint8_t)((BLOSC2LZ_EXTENDED_LZ << CODEC_SHIFT) | tag);
  if (level < 7 || stride < 256 || len % typesize != 0) return best ? best + 1 : 0;

  int budget = best ? best - 1 : cap - 1;
  if (typesize == 1) {
    int mode;
    int n = pack_byte_candidate(worker, src, len, filtered == tmp ? scratch : tmp,
                                budget, best != 0, &mode);
    if (n) {
      dest[0] = (uint8_t)(mode << CODEC_SHIFT);
      memcpy(dest + 1, worker->tmp4, n);
      if (mode == BLOSC2LZ_SEPARATED) return n + 1;
      best = n;
      budget = best - 1;
    }
    else if (sparse && delta && (!best || best <= len / 4)) {
      n = try_separated(worker, filtered, len, dest, budget, tag, false);
      if (n) return n;
    }
  }

  // At 4x or better the normal plane retry stops. Also allow an exact-size
  // destination where the initial LZ result may not have fit.
  sparse = typesize > 1 && (best ? best <= len / 4 : cap < len) &&
           (sampled ? sparse : probe_sparse(src, stride, typesize, &delta));
  bool planes = level >= 8 && stride < (1 << 24) &&
                (!best || best > (level == 8 ? len - len / 4 : len / 4));
  if (!sparse && !planes) return best ? best + 1 : 0;

  // Both retries use byte planes. A byte-shuffled first pass left them in tmp.
  if (layout == BLOSC_BITSHUFFLE && typesize > 1 && blosc2_shuffle(typesize, len, src, tmp) != len) {
    return BLOSC2_ERROR_FILTER_PIPELINE;
  }
  if (sparse) {
    int n = try_sparse_planes(worker, tmp, len, scratch, dest, budget, tag, delta);
    if (n) return n;
  }
  if (planes) {
    if (layout == BLOSC_BITSHUFFLE) {
      layout = typesize == 1 ? BLOSC_NOSHUFFLE : BLOSC_SHUFFLE;
      filtered = filter_bytes(typesize == 1 ? src : tmp, len, typesize, 9, layout, scratch, &tag);
    }
    // Try signed steps in the idle filter buffer, preserving the first result.
    int n = pack_planes(filtered, stride, typesize, worker->tmp4, budget, state,
                        filtered == tmp ? scratch : tmp);
    if (n) {
      dest[0] = (uint8_t)((BLOSC2LZ_PLANES << CODEC_SHIFT) | tag);
      memcpy(dest + 1, worker->tmp4, n);
      best = n;
    }
  }
  return best ? best + 1 : 0;
}

int blosc2lz_decode_payload(uint8_t tag, const uint8_t* src, int size, uint8_t* dest, int len,
                            int typesize, uint8_t* scratch) {
  if (size <= 0 || len <= 0 || typesize <= 0) return 0;
  switch (tag >> CODEC_SHIFT) {
    case BLOSC2LZ_EXTENDED_LZ:
      return blosclz_decompress_extended(src, size, dest, len);
    case BLOSC2LZ_PALETTE:
      if (typesize != 1 || (tag & 7)) return 0;
      return unpack_palette(src, size, dest, len);
    case BLOSC2LZ_SPARSE:
      if (typesize == 1 ? (tag & 7) != 0 : (tag & SHUFFLE_MASK) != BLOSC_SHUFFLE) return 0;
      return unpack_sparse(src, size, dest, len);
    case BLOSC2LZ_SEPARATED:
      if ((tag & SHUFFLE_MASK) != (typesize == 1 ? BLOSC_NOSHUFFLE : BLOSC_SHUFFLE)) return 0;
      return unpack_separated(src, size, dest, len, scratch);
    case BLOSC2LZ_PLANES:
      if ((tag & SHUFFLE_MASK) == BLOSC_BITSHUFFLE) return 0;
      return unpack_planes(src, size, dest, len, typesize);
    default:
      return 0;
  }
}

int blosc2lz_decompress(const uint8_t* src, int size, uint8_t* dest, int len, int typesize,
                        uint8_t* tmp, uint8_t* scratch) {
  if (size <= 1) return BLOSC2_ERROR_DATA;
  uint8_t tag = *src++;
  int layout = tag & SHUFFLE_MASK;
  bool delta = (tag & DELTA_FLAG) != 0;
  int byte_layout = typesize == 1 ? BLOSC_NOSHUFFLE : BLOSC_SHUFFLE;
  if ((tag & RESERVED_MASK) || (layout != byte_layout && layout != BLOSC_BITSHUFFLE) ||
      (layout == BLOSC_BITSHUFFLE && delta)) {
    return BLOSC2_ERROR_DATA;
  }

  bool fused = false;
#ifdef BLOSC_FUSED_SHUFFLE_BYTEDELTA
  fused = delta && layout == BLOSC_SHUFFLE && (typesize == 2 || typesize == 4 || typesize == 8) &&
          shuffle_bytedelta_available();
#endif
  // The secondary codec or wrapper can still hold the input in scratch.
  // Decode using only tmp and dest until the entire payload has been consumed.
  uint8_t* planes = layout == BLOSC_NOSHUFFLE ? dest : tmp;
  uint8_t* other = planes == dest ? tmp : dest;
  uint8_t* decoded = delta && !fused ? other : planes;
  int n = blosc2lz_decode_payload(tag, src, size - 1, decoded, len, typesize, decoded == tmp ? dest : tmp);
  if (n != len) return BLOSC2_ERROR_DATA;
  if (fused) {
    return shuffle_bytedelta_backward(tmp, dest, len, typesize) ? len : BLOSC2_ERROR_FILTER_PIPELINE;
  }
  if (delta) bytedelta_backward(decoded, planes, len, (uint8_t)typesize, NULL, 0);
  if (layout == BLOSC_BITSHUFFLE) {
    return bitunshuffle(typesize, len, tmp, dest, scratch, BLOSC2_VERSION_FORMAT);
  }
  if (layout == BLOSC_SHUFFLE) return blosc2_unshuffle(typesize, len, tmp, dest);
  return len;
}
