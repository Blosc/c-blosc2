/* Blizz adaptive block codec. BSD 3-Clause (see LICENSE.txt). */
#if defined(USING_CMAKE)
#include "config.h"
#endif
#include "blizz.h"
#include "blizz-nf12.h"
#include "bytedelta.h"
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

int blizz_choose_shuffle(const uint8_t* src, int len, int typesize, int clevel) {
  // Sample 64 elements. Constant bytes are already cheap after byte shuffle.
  // Count the extra constant bits that only bitshuffle can isolate.
  int plain = typesize == 1 ? BLOSC_NOSHUFFLE : BLOSC_SHUFFLE;
  if (len < 64 * typesize) {
    return plain;
  }
  int stable = 0, repeated = 0;
  bool keep_bits = false, extra_runs = false;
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
    extra_runs |= same == 63 || (!repetitive && same >= 8);
    // Preserve stable bits in busy planes even when other bytes are padding.
    keep_bits |= !repetitive && varying != 0xff;
    if (varying) {
      for (unsigned bits = varying ^ 255u; bits; bits &= bits - 1) {
        ++stable;
      }
    }
  }
  // At higher levels prefer bitshuffle in borderline cases, unless a constant
  // plane or runs in a busier plane also favor byte shuffle and ByteDelta.
  int quarters = (clevel <= 2 || extra_runs) ? 2 : 3;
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

bool blizz_skip_bitshuffle(const uint8_t* src, int len, int typesize, int clevel,
                           uint8_t* scratch) {
  /* The probe level selects a BloscLZ threshold. Both windows must fit
   * within single planes, with no trailing unshuffled elements. */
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
  int budget = clevel <= 3 ? 256 : clevel <= 5 ? 512 : 1024;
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

static inline int load24(const uint8_t* src) {
  return src[0] | (src[1] << 8) | (src[2] << 16);
}

static inline void store24(uint8_t* dst, int n) {
  dst[0] = (uint8_t)n;
  dst[1] = (uint8_t)(n >> 8);
  dst[2] = (uint8_t)(n >> 16);
}

// Canonical Huffman codes. Five 11-bit symbols fit a word at any bit offset.
enum { HUF_BITS = 11, HUF_SLOTS = 1 << HUF_BITS };

#if defined(_MSC_VER)
  #define HUF_INLINE static __forceinline
  #define HUF_NOINLINE static __declspec(noinline)
  #define HUF_RESTRICT __restrict
#elif defined(__GNUC__) || defined(__clang__)
  #define HUF_INLINE static inline __attribute__((always_inline))
  #define HUF_NOINLINE static __attribute__((noinline))
  #define HUF_RESTRICT restrict
#else
  #define HUF_INLINE static inline
  #define HUF_NOINLINE static
  #define HUF_RESTRICT restrict
#endif

// BMI2 lets each stream shift by a different register. Keep baseline
// binaries portable, and skip dispatch if the entire build targets BMI2.
#if defined(BLOSC_HAVE_CPU_FEAT_INTRIN) && defined(__x86_64__) && !defined(__BMI2__)
  #define HUF_BMI2 static __attribute__((noinline, target("bmi2")))
#endif

static int huffman_lengths(const uint8_t* src, int len, uint8_t* symbols, int* counts) {
  uint32_t hist[4][256] = {0};
  int k = 0;
  for (; k <= len - 4; k += 4) {
    ++hist[0][src[k]];
    ++hist[1][src[k + 1]];
    ++hist[2][src[k + 2]];
    ++hist[3][src[k + 3]];
  }
  for (; k < len; ++k) ++hist[0][src[k]];
  // Sort the leaves by weight. Each used symbol occupies at least one table slot.
  uint32_t weight[2 * 256 - 1];
  int parent[2 * 256 - 1], n = 0;
  for (int b = 0; b < 256; ++b) {
    uint32_t f = hist[0][b] + hist[1][b] + hist[2][b] + hist[3][b];
    if (!f) continue;
    if (f < (unsigned)len / HUF_SLOTS) f = (unsigned)len / HUF_SLOTS;
    int i = n++;
    while (i && f < weight[i - 1]) {
      weight[i] = weight[i - 1];
      symbols[i] = symbols[i - 1];
      --i;
    }
    weight[i] = f;
    symbols[i] = (uint8_t)b;
  }
  if (n < 2) return 0;
  // The merged subtrees form a second sorted queue.
  int leaf = 0, tree = n;
  for (int i = n; i < 2 * n - 1; ++i) {
    weight[i] = 0;
    for (int j = 0; j < 2; ++j) {
      int child = leaf < n && (tree == i || weight[leaf] <= weight[tree]) ? leaf++ : tree++;
      parent[child] = i;
      weight[i] += weight[child];
    }
  }
  // Reuse parent links for depths. Clipping long codes overfills the lookup table.
  parent[2 * n - 2] = 0;
  int slots = 0;
  for (int i = 2 * n - 3; i >= 0; --i) {
    int depth = parent[parent[i]] + 1;
    parent[i] = depth;
    if (i >= n) continue;
    if (depth > HUF_BITS) depth = HUF_BITS;
    counts[depth]++;
    slots += HUF_SLOTS >> depth;
  }
  // Split a shorter leaf and drop one maximum-length leaf to free one slot.
  while (slots > HUF_SLOTS) {
    int d = HUF_BITS - 1;
    while (!counts[d]) --d;
    --counts[d];
    counts[d + 1] += 2;
    --counts[HUF_BITS];
    --slots;
  }
  return n;
}

HUF_INLINE int huffman_write_core(const uint8_t* HUF_RESTRICT src, int len,
                                  uint8_t* HUF_RESTRICT out, int cap,
                                  const uint32_t* HUF_RESTRICT codes) {
  uint64_t bits = 0;
  unsigned used = 0;
  int i = 0, pos = 0;
  // The low six bits of each entry hold its length. Five lengths sum to at most 55.
  for (; i <= len - 5 && pos <= cap - 8; i += 5) {
    unsigned total = 0;
    uint64_t group = 0;
    for (int j = 4; j >= 0; --j) {
      uint32_t entry = codes[src[i + j]];
      group |= (uint64_t)(entry >> 6) << (total & 63);
      total += entry;
    }
    bits = (bits << (total & 63)) | group;
    used += total & 63;
    uint64_t word = bits << (64 - used);
    endian_handler(false, out + pos, &word, 8);
    pos += used >> 3;
    used &= 7;
  }
  for (; i < len; ++i) {
    uint32_t entry = codes[src[i]];
    bits = (bits << (entry & 63)) | (entry >> 6);
    used += entry & 63;
    while (used >= 8) {
      if (pos == cap) return 0;
      used -= 8;
      out[pos++] = (uint8_t)(bits >> used);
    }
  }
  if (used) {
    if (pos == cap) return 0;
    out[pos++] = (uint8_t)(bits << (8 - used));
  }
  return pos;
}

#ifdef HUF_BMI2
HUF_BMI2 int huffman_write_bmi2(const uint8_t* src, int len, uint8_t* out, int cap,
                                const uint32_t* codes) {
  return huffman_write_core(src, len, out, cap, codes);
}
#endif

static int huffman_write(const uint8_t* src, int len, uint8_t* out, int cap, const uint32_t* codes) {
#ifdef HUF_BMI2
  if (__builtin_cpu_supports("bmi2")) return huffman_write_bmi2(src, len, out, cap, codes);
#endif
  return huffman_write_core(src, len, out, cap, codes);
}

static int huffman_encode(const uint8_t* src, int len, uint8_t* out, int cap) {
  if (cap <= 1) return 0;
  // The initial byte in a delta plane is a literal and can distort a small alphabet.
  *out++ = *src++;
  --len;
  --cap;
  int counts[HUF_BITS + 1] = {0};
  uint8_t symbols[256];
  int n = huffman_lengths(src, len, symbols, counts);
  // Code counts by length, symbols in code order, then three 24-bit stream sizes.
  int pos = HUF_BITS + n + 9;
  // The only unrepresentable count (256 eight-bit codes) cannot save space.
  if (!n || counts[8] == 256 || cap <= pos) return 0;
  uint32_t codes[256];
  int code = 0, k = 0;
  for (int d = 1; d <= HUF_BITS; ++d) {
    out[d - 1] = (uint8_t)counts[d];
    code <<= 1;
    for (int j = 0; j < counts[d]; ++j) {
      uint8_t b = symbols[n - 1 - k];
      out[HUF_BITS + k++] = b;
      codes[b] = (uint32_t)(code++ << 6) | d;
    }
  }
  // Each stream covers a contiguous quarter. The last takes the remainder.
  uint8_t* sizes = out + HUF_BITS + n;
  int quarter = len / 4;
  for (int j = 0; j < 4; ++j) {
    int count = quarter + (j == 3 ? len % 4 : 0);
    int bytes = huffman_write(src + j * quarter, count, out + pos, cap - pos, codes);
    if (!bytes) return 0;
    if (j < 3) store24(sizes + 3 * j, bytes);
    pos += bytes;
  }
  return pos + 1;
}

// Each lookup consumes up to 11 bits. Store the bit count in the low six
// bits, the symbol count in the next two and up to three bytes above them.
static int huffman_table(const uint8_t* src, int size, int len, uint32_t* table,
                         uint8_t* lengths, int* stride) {
  const uint8_t* symbols = src + HUF_BITS;
  // Keep the code lengths in canonical order for the nested lookup-table
  // loops, and indexed by byte for decoding the tail.
  uint8_t sym_len[256];
  int n = 0, slots = 0, longest = 0;
  for (int d = 1; d <= HUF_BITS; ++d) {
    int count = src[d - 1];
    if (count) longest = d;
    if (n + count > 256 || n + count > size - HUF_BITS - 9) return 0;
    for (int i = 0; i < count; ++i) {
      uint8_t b = symbols[n];
      if (lengths[b]) return 0;
      sym_len[n++] = (uint8_t)d;
      lengths[b] = (uint8_t)d;
    }
    slots += count * (HUF_SLOTS >> d);
  }
  if (slots != HUF_SLOTS) return 0;

  // Use the average bits per symbol to budget table setup. Below 6 bits
  // try pairs, below 3.5 try triples. Prefer a fixed stride when every
  // pair fits in the 11-bit window.
  bool pairs = size * 8 < len * 6;
  bool fixed_pairs = longest <= HUF_BITS / 2;
  bool triples = !fixed_pairs && size * 16 < len * 7;
  *stride = !pairs ? 1 : (fixed_pairs ? 2 : 0);

  // Canonical order puts short codes first. Fill the ranges for longer
  // sequences first, then use the shorter prefix for all remaining slots.
  int pos = 0;
  for (int i = 0; i < n; ++i) {
    int d = sym_len[i];
    uint32_t one = ((uint32_t)symbols[i] << 8) | (1 << 6) | d;
    int end = pos + (HUF_SLOTS >> d);
    for (int j = 0; pairs && j < n; ++j) {
      int e = sym_len[j];
      if (d + e > HUF_BITS) break;
      uint32_t two = (one + (1 << 6) + e) | ((uint32_t)symbols[j] << 16);
      int stop = pos + (HUF_SLOTS >> (d + e));
      for (int k = 0; triples && k < n; ++k) {
        int f = sym_len[k];
        if (d + e + f > HUF_BITS) break;
        uint32_t three = (two + (1 << 6) + f) | ((uint32_t)symbols[k] << 24);
        int limit = pos + (HUF_SLOTS >> (d + e + f));
        while (pos < limit) table[pos++] = three;
      }
      while (pos < stop) table[pos++] = two;
    }
    while (pos < end) table[pos++] = one;
  }
  return HUF_BITS + n;
}

// A fixed stride lets all four streams share one output offset.
// Five lookups use at most 55 bits per stream.
HUF_INLINE void huffman_read4_fixed(const uint8_t* HUF_RESTRICT src, uint8_t* HUF_RESTRICT out,
                                    const uint32_t* HUF_RESTRICT table, int quarter,
                                    int* HUF_RESTRICT bit, const int* HUF_RESTRICT end,
                                    int* HUF_RESTRICT used, int stride) {
  int b[4] = {bit[0], bit[1], bit[2], bit[3]};
  int e[4] = {end[0] - 64, end[1] - 64, end[2] - 64, end[3] - 64};
  int i = 0;
  while (i <= quarter - 5 * stride) {
    if (b[0] > e[0] || b[1] > e[1] || b[2] > e[2] || b[3] > e[3]) break;
    uint64_t word[4];
    for (int j = 0; j < 4; ++j) {
      endian_handler(false, &word[j], src + ((unsigned)b[j] >> 3), 8);
      word[j] <<= b[j] & 7;
    }
    for (int k = 0; k < 5; ++k) {
      for (int j = 0; j < 4; ++j) {
        uint32_t entry = table[word[j] >> (64 - HUF_BITS)];
        uint32_t bytes = entry >> 8;
        uint8_t* dst = out + j * quarter;
        if (stride == 1) {
          dst[i + k] = (uint8_t)bytes;
        }
        else {
          uint16_t pair = (uint16_t)bytes;
          endian_handler(true, dst + i + 2 * k, &pair, 2);
        }
        if (k < 4) word[j] <<= entry & 63;
        b[j] += entry & 63;
      }
    }
    i += 5 * stride;
  }
  for (int j = 0; j < 4; ++j) {
    bit[j] = b[j];
    used[j] = i;
  }
}

// Each lookup emits one to three bytes. Advance four independent pointers
// and keep this loop separate to reduce register spills on x86-64.
HUF_INLINE void huffman_read4_variable_core(
    const uint8_t* HUF_RESTRICT src, uint8_t* HUF_RESTRICT out,
    const uint32_t* HUF_RESTRICT table, int quarter, int* HUF_RESTRICT bit,
    const int* HUF_RESTRICT end, int* HUF_RESTRICT used) {
  uint8_t* d0 = out;
  uint8_t* d1 = out + quarter;
  uint8_t* d2 = out + 2 * quarter;
  uint8_t* d3 = out + 3 * quarter;
  const uint8_t* l0 = d0 + quarter - 16;
  const uint8_t* l1 = d1 + quarter - 16;
  const uint8_t* l2 = d2 + quarter - 16;
  const uint8_t* l3 = d3 + quarter - 16;
  int e0 = end[0] - 64, e1 = end[1] - 64, e2 = end[2] - 64, e3 = end[3] - 64;
  int b0 = bit[0], b1 = bit[1], b2 = bit[2], b3 = bit[3];
  while (d0 <= l0 && d1 <= l1 && d2 <= l2 && d3 <= l3 &&
         b0 <= e0 && b1 <= e1 && b2 <= e2 && b3 <= e3) {
    uint64_t w0, w1, w2, w3;
    endian_handler(false, &w0, src + ((unsigned)b0 >> 3), 8); w0 <<= b0 & 7;
    endian_handler(false, &w1, src + ((unsigned)b1 >> 3), 8); w1 <<= b1 & 7;
    endian_handler(false, &w2, src + ((unsigned)b2 >> 3), 8); w2 <<= b2 & 7;
    endian_handler(false, &w3, src + ((unsigned)b3 >> 3), 8); w3 <<= b3 & 7;
#if defined(__GNUC__) && __GNUC__ >= 8 && !defined(__clang__)
    #pragma GCC unroll 1
#endif
    for (int k = 0; k < 5; ++k) {
      uint32_t t0 = table[w0 >> (64 - HUF_BITS)];
      uint32_t t1 = table[w1 >> (64 - HUF_BITS)];
      uint32_t t2 = table[w2 >> (64 - HUF_BITS)];
      uint32_t t3 = table[w3 >> (64 - HUF_BITS)];
      uint32_t v0 = t0 >> 8, v1 = t1 >> 8, v2 = t2 >> 8, v3 = t3 >> 8;
      // The fifth store ends at most 4 * 3 + 4 bytes into this batch.
      endian_handler(true, d0, &v0, 4); d0 += (t0 >> 6) & 3;
      endian_handler(true, d1, &v1, 4); d1 += (t1 >> 6) & 3;
      endian_handler(true, d2, &v2, 4); d2 += (t2 >> 6) & 3;
      endian_handler(true, d3, &v3, 4); d3 += (t3 >> 6) & 3;
      w0 <<= t0 & 63; w1 <<= t1 & 63; w2 <<= t2 & 63; w3 <<= t3 & 63;
      b0 += t0 & 63; b1 += t1 & 63; b2 += t2 & 63; b3 += t3 & 63;
    }
  }
  bit[0] = b0; bit[1] = b1; bit[2] = b2; bit[3] = b3;
  used[0] = (int)(d0 - out);
  used[1] = (int)(d1 - (out + quarter));
  used[2] = (int)(d2 - (out + 2 * quarter));
  used[3] = (int)(d3 - (out + 3 * quarter));
}

HUF_NOINLINE void huffman_read4_variable(const uint8_t* src, uint8_t* out, const uint32_t* table,
                                         int quarter, int* bit, const int* end, int* used) {
  huffman_read4_variable_core(src, out, table, quarter, bit, end, used);
}

#ifdef HUF_BMI2
HUF_BMI2 void huffman_read4_variable_bmi2(const uint8_t* src, uint8_t* out, const uint32_t* table,
                                          int quarter, int* bit, const int* end, int* used) {
  huffman_read4_variable_core(src, out, table, quarter, bit, end, used);
}

HUF_BMI2 void huffman_read4_s1_bmi2(const uint8_t* src, uint8_t* out, const uint32_t* table,
                                    int quarter, int* bit, const int* end, int* used) {
  huffman_read4_fixed(src, out, table, quarter, bit, end, used, 1);
}

HUF_BMI2 void huffman_read4_s2_bmi2(const uint8_t* src, uint8_t* out, const uint32_t* table,
                                    int quarter, int* bit, const int* end, int* used) {
  huffman_read4_fixed(src, out, table, quarter, bit, end, used, 2);
}
#endif

static int huffman_decode(const uint8_t* src, int size, uint8_t* out, int len) {
  if (size < HUF_BITS + 10 || size >= len || len < 256 || len >= (1 << 24)) return 0;
  *out++ = *src++;
  --len;
  --size;
  uint32_t table[HUF_SLOTS];
  uint8_t lengths[256] = {0};
  int stride;
  int pos = huffman_table(src, size, len, table, lengths, &stride);
  if (!pos) return 0;
  const uint8_t* sizes = src + pos;
  pos += 9;
  int bit[4], end[4], quarter = len / 4;
  for (int j = 0; j < 4; ++j) {
    int bytes = j == 3 ? size - pos : load24(sizes + 3 * j);
    if (bytes < (quarter + 7) / 8 || bytes > size - pos) return 0;
    bit[j] = pos * 8;
    pos += bytes;
    end[j] = pos * 8;
  }
  int used[4] = {0};
#ifdef HUF_BMI2
  if (__builtin_cpu_supports("bmi2")) {
    if (stride == 1) huffman_read4_s1_bmi2(src, out, table, quarter, bit, end, used);
    else if (stride == 2) huffman_read4_s2_bmi2(src, out, table, quarter, bit, end, used);
    else huffman_read4_variable_bmi2(src, out, table, quarter, bit, end, used);
  }
  else
#endif
  {
    if (stride == 1) huffman_read4_fixed(src, out, table, quarter, bit, end, used, 1);
    else if (stride == 2) huffman_read4_fixed(src, out, table, quarter, bit, end, used, 2);
    else huffman_read4_variable(src, out, table, quarter, bit, end, used);
  }

  // Finish each quarter independently and require exact consumption with zero padding.
  for (int j = 0; j < 4; ++j) {
    int stop = quarter + (j == 3 ? len % 4 : 0);
    for (int k = used[j]; k < stop;) {
      if (bit[j] >= end[j]) return 0;
      const uint8_t* p = src + (bit[j] >> 3);
      int bytes = (end[j] >> 3) - (bit[j] >> 3);
      unsigned bits = (p[0] << 16) | (bytes > 1 ? p[1] << 8 : 0) | (bytes > 2 ? p[2] : 0);
      uint32_t entry = table[((bits << (bit[j] & 7)) >> (24 - HUF_BITS)) & (HUF_SLOTS - 1)];
      uint32_t bytes_out = entry >> 8;
      if (stop - k >= 4) {
        endian_handler(true, out + j * quarter + k, &bytes_out, 4);
        k += (entry >> 6) & 3;
        bit[j] += entry & 63;
      }
      else {
        out[j * quarter + k++] = (uint8_t)bytes_out;
        bit[j] += lengths[(uint8_t)bytes_out];
      }
    }
    int pad = end[j] - bit[j];
    if (pad < 0 || pad > 7 || (src[(end[j] >> 3) - 1] & ((1 << pad) - 1))) return 0;
  }
  return len + 1;
}

// A plane has a mode byte and a little-endian 24-bit payload size.
// Plane mode 2 is reserved.
enum { PLANE_RAW, PLANE_LZ, PLANE_STEPS = 3, PLANE_HUFFMAN = 4, PLANE_PACKED_STEPS = 5 };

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
    int n = 0;
    if (entropy && stats.zeros * 3 >= 2 * 256 && space > 3) {
      // A Huffman symbol costs at least a bit. Fold sparse signed changes into gaps first.
      int steps = pack_gaps(src, stride, trial, stride / 3, true, NULL);
      if (steps >= 256) {
        int limit = space < steps ? space : steps - 1;
        n = huffman_encode(trial, steps, out + pos + 3, limit - 3);
        if (n) {
          store24(out + pos, steps);
          n += 3;
          header[0] = PLANE_PACKED_STEPS;
        }
      }
    }
    if (!n) {
      n = entropy ? huffman_encode(src, stride, out + pos, space) :
                    blosclz_compress_extended(9, src, stride, out + pos, space, state);
      header[0] = entropy ? PLANE_HUFFMAN : PLANE_LZ;
    }
    // Sparse planes can beat either encoder. Only keep a strictly smaller payload.
    if (header[0] != PLANE_PACKED_STEPS && stats.zeros >= 224 && stats.zeros < 256 &&
        (!n || n > stride / 128)) {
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
    store24(header + 1, n);
    pos += n;
  }
  return pos;
}

static int unpack_planes(const uint8_t* src, int size, uint8_t* out, int len, int planes,
                         uint8_t* scratch) {
  if (len % planes) return 0;
  int stride = len / planes;
  for (int p = 0; p < planes; ++p, out += stride) {
    if (size < 4) return 0;
    int mode = src[0], n = load24(src + 1);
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
      case PLANE_PACKED_STEPS: {
        if (!scratch || n <= 3) return 0;
        int steps = load24(src);
        if (steps < 256 || steps > stride || huffman_decode(src + 3, n - 3, scratch, steps) != steps ||
            unpack_steps(scratch, steps, out, stride) != stride) return 0;
        break;
      }
      case PLANE_HUFFMAN:
        if (huffman_decode(src, n, out, stride) != stride) return 0;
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
  dest[0] = (uint8_t)((BLIZZ_SEPARATED << CODEC_SHIFT) | tag);
  if (trial != dest + 1) memcpy(dest + 1, trial, n);
  return n + 1;
}

// Probe original bytes before differencing turns isolated values into pairs.
static int pack_byte_candidate(struct thread_context* worker, const uint8_t* src, int len,
                               uint8_t* workspace, int budget, bool have_best, int* mode) {
  sample_stats stats = sample_bytes(src, len);
  uint8_t* candidate = worker->tmp4;
  if (stats.zeros >= 205) {
    // If LZ didn't fit, the raw pairs can exceed the final output budget.
    int limit = have_best && budget < len / 2 ? budget : len / 2;
    int n = pack_separated(src, len, limit, workspace, candidate, worker->blosclz_state, false);
    if (n && n <= budget) {
      *mode = BLIZZ_SEPARATED;
      return n;
    }
    *mode = BLIZZ_SPARSE;
    return pack_gaps(src, len, candidate, budget, false, NULL);
  }
  if (worker->parent_context->clevel >= 7 && stats.symbols <= 16) {
    *mode = BLIZZ_PALETTE;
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
  int n = try_separated(worker, bytes, len, dest, budget, sparse_tag, false);
  if (n) return n;
  n = pack_gaps(bytes, len, worker->tmp4, budget, false, NULL);
  if (!n) return 0;
  dest[0] = (uint8_t)((BLIZZ_SPARSE << CODEC_SHIFT) | sparse_tag);
  memcpy(dest + 1, worker->tmp4, n);
  return n + 1;
}

// Only skip the bitshuffle pass for noisy low bytes and a more predictable
// final byte. Checking both bit variation and distinct steps protects counters
// whose outer bits look random but whose interior bit planes compress well.
// The caller has already checked that at least 64 whole elements are present.
static bool prefer_direct_planes(const uint8_t* src, int typesize) {
  enum { SAMPLE = 64, HALF = SAMPLE / 2 };
  for (int p = 0; p < typesize; ++p) {
    uint8_t seen[256] = {0};
    uint8_t prev = src[p];
    int distinct = 0, varying = 0;
    for (int i = 1; i < SAMPLE; ++i) {
      uint8_t cur = src[i * typesize + p];
      uint8_t step = (uint8_t)(cur - prev);
      distinct += !seen[step];
      seen[step] = 1;
      varying |= cur ^ prev;
      prev = cur;
    }
    if (p == typesize - 1) return distinct >= 2 && distinct < HALF;
    if (varying != 0xff || distinct < HALF) return false;
  }
  return false;
}

// Predict whether packing will help. The packer checks the whole block.
static bool prefer_nf12(const uint8_t* src, int len) {
  // Skip leading padding and leave repeated rows to LZ.
  if (len >= 256) {
    const uint8_t* middle = src + 2 * (len / 4);
    if (memcmp(src, middle, 16) == 0) return false;
    src = middle;
  }
  int changes = 0, low = src[1] & 127, high = low;
  for (int i = 1; i < 64; ++i) {
    int magnitude = src[2 * i + 1] & 127;
    if (magnitude < low) low = magnitude;
    if (magnitude > high) high = magnitude;
    changes += (src[2 * i + 1] ^ src[2 * i - 1]) >> 7;
  }
  return changes >= 8 && high - low >= 2 && prefer_direct_planes(src, 2);
}

int blizz_compress(struct thread_context* worker, const uint8_t* src, int len,
                   uint8_t* dest, int cap, uint8_t* tmp, uint8_t* scratch) {
  if (cap <= 1) return 0;
  int level = worker->parent_context->clevel;
  int typesize = worker->parent_context->typesize;
  if (typesize == 2 && level <= 5 && len >= 128 && len % 2 == 0 && prefer_nf12(src, len)) {
    int n = nf12_encode(src, len, dest + 1, cap - 1);
    if (n > 0 && n + 1 < len) {
      dest[0] = BLIZZ_NF12_TAG;
      return n + 1;
    }
  }
  // L3 keeps the cheap rejection preview but uses the specialized 16-bit
  // hash table for blocks that pass. L4 and L5 bypass this preview.
  int inner = level <= 2 ? 2 * level - 1 : 9;
  int layout = blizz_choose_shuffle(src, len, typesize, level);
  if (level <= 3 && layout == BLOSC_BITSHUFFLE &&
      blizz_skip_bitshuffle(src, len, typesize, 2 * level - 1, scratch)) {
    return 0;
  }

  int stride = len / typesize;
  bool whole_planes = stride >= 256 && len % typesize == 0;
  bool can_pack = level >= 6 && whole_planes && stride < (1 << 24);
  blosclz_state* state = blosclz_get_state(worker);
  if (!state) return BLOSC2_ERROR_MEMORY_ALLOC;

  // If both outer bit planes fail the L1 probe, a direct plane encoding can
  // save a complete bitshuffle and LZ pass. Fall back to LZ if it doesn't fit.
  uint8_t tag;
  if (can_pack && layout == BLOSC_BITSHUFFLE &&
      prefer_direct_planes(src, typesize) &&
      blizz_skip_bitshuffle(src, len, typesize, 1, scratch)) {
    if (blosc2_shuffle(typesize, len, src, tmp) != len) return BLOSC2_ERROR_FILTER_PIPELINE;
    const uint8_t* bytes = filter_bytes(tmp, len, typesize, level, BLOSC_SHUFFLE, scratch, &tag);
    int n = pack_planes(bytes, stride, typesize, dest + 1, cap - 1, state,
                        bytes == tmp ? scratch : tmp);
    if (n && n < len - 1) {
      dest[0] = (uint8_t)((BLIZZ_PLANES << CODEC_SHIFT) | tag);
      return n + 1;
    }
    can_pack = false;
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
  const uint8_t* filtered = filter_bytes(transposed, len, typesize, level, layout, scratch, &tag);

  // Only try an early exit when the desired byte layout is already available.
  bool delta = false;
  bool sampled = level >= 5 && whole_planes &&
                 (typesize == 1 ? tag == DELTA_FLAG : layout == BLOSC_SHUFFLE);
  bool sparse = sampled && probe_sparse(src, stride, typesize, &delta);
  if (sparse && (delta ? (tag & DELTA_FLAG) != 0 : typesize > 1)) {
    int n = try_separated(worker, delta ? filtered : tmp, len, dest, cap - 1,
                          delta ? tag : BLOSC_SHUFFLE, true);
    if (n) return n;
  }

  // The actual LZ result limits the work and the byte budget of later attempts.
  int best = blosclz_compress_extended(inner, filtered, len, dest + 1, cap - 1, state);
  dest[0] = (uint8_t)((BLIZZ_EXTENDED_LZ << CODEC_SHIFT) | tag);
  if (level < 5 || !whole_planes) return best ? best + 1 : 0;

  int budget = best ? best - 1 : cap - 1;
  if (typesize == 1) {
    int mode;
    int n = pack_byte_candidate(worker, src, len, filtered == tmp ? scratch : tmp,
                                budget, best != 0, &mode);
    if (n) {
      dest[0] = (uint8_t)(mode << CODEC_SHIFT);
      memcpy(dest + 1, worker->tmp4, n);
      if (mode == BLIZZ_SEPARATED) return n + 1;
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
  // Retry above 75%, 50%, or 25% of the original size at levels 7, 8, 9.
  bool planes = level >= 7 && can_pack &&
                (!best || (int64_t)best * 4 > (int64_t)len * (10 - level));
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
      dest[0] = (uint8_t)((BLIZZ_PLANES << CODEC_SHIFT) | tag);
      memcpy(dest + 1, worker->tmp4, n);
      best = n;
    }
  }
  return best ? best + 1 : 0;
}

int blizz_decode_payload(uint8_t tag, const uint8_t* src, int size, uint8_t* dest, int len,
                         int typesize, uint8_t* scratch) {
  if (size <= 0 || len <= 0 || typesize <= 0) return 0;
  switch (tag >> CODEC_SHIFT) {
    case BLIZZ_EXTENDED_LZ:
      return blosclz_decompress_extended(src, size, dest, len);
    case BLIZZ_PALETTE:
      if (typesize != 1 || (tag & 7)) return 0;
      return unpack_palette(src, size, dest, len);
    case BLIZZ_SPARSE:
      if (typesize == 1 ? (tag & 7) != 0 : (tag & SHUFFLE_MASK) != BLOSC_SHUFFLE) return 0;
      return unpack_sparse(src, size, dest, len);
    case BLIZZ_SEPARATED:
      if ((tag & SHUFFLE_MASK) != (typesize == 1 ? BLOSC_NOSHUFFLE : BLOSC_SHUFFLE)) return 0;
      return unpack_separated(src, size, dest, len, scratch);
    case BLIZZ_PLANES:
      if ((tag & SHUFFLE_MASK) == BLOSC_BITSHUFFLE) return 0;
      return unpack_planes(src, size, dest, len, typesize, scratch);
    default:
      return 0;
  }
}

int blizz_decompress(const uint8_t* src, int size, uint8_t* dest, int len, int typesize,
                     uint8_t* tmp, uint8_t* scratch) {
  if (size <= 1) return BLOSC2_ERROR_DATA;
  uint8_t tag = *src++;
  if (tag == BLIZZ_NF12_TAG) {
    if (typesize != 2) return BLOSC2_ERROR_DATA;
    return nf12_decode(src, size - 1, dest, len);
  }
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
  int n = blizz_decode_payload(tag, src, size - 1, decoded, len, typesize, decoded == tmp ? dest : tmp);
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
