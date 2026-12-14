/* Experimental per-stream codec. BSD 3-Clause (see LICENSE.txt). */
#include "adapt1.h"
#include <string.h>
#include "blosclz.h"
#include "lz4.h"
#include "shuffle.h"
#include "../plugins/filters/bytedelta/bytedelta.h"

enum { SHUFFLE_MASK = 3, DELTA_FLAG = 4, CODEC_SHIFT = 3, RESERVED_MASK = 0xc0 };

bool adapt1_valid_meta(uint8_t meta) {
  return (meta & 3) != 3 && (meta & 0xc0) == 0 &&
         !((meta & BLOSC_ADAPT1_AUTO_SHUFFLE) && (meta & (BLOSC_ADAPT1_BITSHUFFLE | BLOSC_ADAPT1_ALWAYS_DELTA))) &&
         !((meta & BLOSC_ADAPT1_NEVER_DELTA) && (meta & BLOSC_ADAPT1_ALWAYS_DELTA));
}

/* Raw and RLE streams have no tag. Auto mode stores them in input order. */
int adapt1_shuffle(uint8_t meta, int typesize) {
  if (meta & BLOSC_ADAPT1_AUTO_SHUFFLE) {
    return BLOSC_NOSHUFFLE;
  }
  if (meta & BLOSC_ADAPT1_BITSHUFFLE) {
    return BLOSC_BITSHUFFLE;
  }
  return typesize == 1 ? BLOSC_NOSHUFFLE : BLOSC_SHUFFLE;
}

int adapt1_choose_shuffle(const uint8_t* src, int len, int typesize) {
  // Sample 64 elements. Constant bytes are already cheap after byte shuffle.
  // Count the extra constant bits that only bitshuffle can isolate.
  int plain = typesize == 1 ? BLOSC_NOSHUFFLE : BLOSC_SHUFFLE;
  if (len < 64 * typesize) {
    return plain;
  }
  int stable = 0;
  unsigned steps = 0;
  for (int p = 0; p < typesize; ++p) {
    uint8_t prev = src[p];
    unsigned varying = 0;
    for (int i = 1; i < 64; ++i) {
      uint8_t cur = src[i * typesize + p];
      varying |= cur ^ prev;
      steps |= (uint8_t)(cur - prev);
      prev = cur;
    }
    if (varying) {
      for (unsigned bits = varying ^ 255u; bits; bits &= bits - 1) {
        ++stable;
      }
    }
  }
  // Small nonnegative increments across all planes favor ByteDelta.
  // Otherwise require at least one such bit per 32 input bits.
  return steps > 3 && stable * 4 >= typesize ? BLOSC_BITSHUFFLE : plain;
}

int adapt1_inner_codec(uint8_t meta) {
  return (meta & 3) ? (meta & 3) : BLOSC_ADAPT1_BLOSCLZ;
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

const uint8_t* adapt1_filter(const uint8_t* src, int len, int planes, int clevel,
                             uint8_t meta, int shuffle, uint8_t* tmp, uint8_t* tag) {
  // In auto mode only byte shuffle can benefit from the delta probe.
  bool skip = (meta & BLOSC_ADAPT1_NEVER_DELTA) ||
              ((meta & BLOSC_ADAPT1_AUTO_SHUFFLE) && shuffle == BLOSC_BITSHUFFLE);
  bool delta = (meta & BLOSC_ADAPT1_ALWAYS_DELTA) ||
               (!skip && sense_delta(src, len, planes, clevel));
  *tag = (uint8_t)((adapt1_inner_codec(meta) << CODEC_SHIFT) | (delta ? DELTA_FLAG : 0) | shuffle);
  if (!delta) {
    return src;
  }
  bytedelta_forward(src, tmp, len, (uint8_t)planes, NULL, 0);
  return tmp;
}

int adapt1_decode(const uint8_t* src, int n, uint8_t* dest, int len, int planes,
                  uint8_t meta, int* layout, uint8_t* tmp, bool* fuse_delta) {
  if (n <= 1) {
    return BLOSC2_ERROR_DATA;
  }
  uint8_t tag = *src++;
  int shuffle = tag & SHUFFLE_MASK;
  if (meta & BLOSC_ADAPT1_AUTO_SHUFFLE) {
    // Compressed unsplit blocks describe their own transpose in the tag.
    if (shuffle != BLOSC_BITSHUFFLE && shuffle != (planes == 1 ? BLOSC_NOSHUFFLE : BLOSC_SHUFFLE)) {
      return BLOSC2_ERROR_DATA;
    }
    *layout = shuffle;
  }
  if ((tag & RESERVED_MASK) || shuffle != *layout) {
    return BLOSC2_ERROR_DATA;
  }
  bool delta = (tag & DELTA_FLAG) != 0;
  int codec = tag >> CODEC_SHIFT;
  if (codec == 0) {
    codec = adapt1_inner_codec(meta);
  }
#ifdef BLOSC_FUSED_SHUFFLE_BYTEDELTA
  // Only an unsplit stream can promise that every plane needs undelta.
  if (delta && shuffle == BLOSC_SHUFFLE && (planes == 2 || planes == 4 || planes == 8) &&
      shuffle_bytedelta_available()) {
    *fuse_delta = true;
    delta = false;
  }
#else
  BLOSC_UNUSED_PARAM(fuse_delta);
#endif
  uint8_t* decoded = delta ? tmp : dest;
  int size;
  switch (codec) {
    case BLOSC_ADAPT1_BLOSCLZ:
      size = blosclz_decompress(src, n - 1, decoded, len);
      break;
    case BLOSC_ADAPT1_LZ4:
      size = LZ4_decompress_safe((const char*)src, (char*)decoded, n - 1, len);
      break;
    default:
      return BLOSC2_ERROR_DATA;
  }
  if (size != len) {
    return BLOSC2_ERROR_DATA;
  }
  if (delta) {
    bytedelta_backward(tmp, dest, len, (uint8_t)planes, NULL, 0);
  }
  return len;
}

int adapt1_finish(const uint8_t* src, uint8_t* dest, int len, int typesize,
                  int shuffle, bool fuse_delta, uint8_t* scratch) {
  if (fuse_delta) {
    return shuffle_bytedelta_backward(src, dest, len, typesize) ? len : BLOSC2_ERROR_FILTER_PIPELINE;
  }
  if (shuffle == BLOSC_BITSHUFFLE) {
    return bitunshuffle(typesize, len, src, dest, scratch, BLOSC2_VERSION_FORMAT);
  }
  if (shuffle == BLOSC_NOSHUFFLE) {
    memcpy(dest, src, len);
    return len;
  }
  return blosc2_unshuffle(typesize, len, src, dest);
}
