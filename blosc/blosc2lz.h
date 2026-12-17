/* Blosc2LZ adaptive block codec. BSD 3-Clause (see LICENSE.txt). */
#ifndef BLOSC_BLOSC2LZ_H
#define BLOSC_BLOSC2LZ_H

#include "blosc2.h"

#define BLOSC2LZ_VERSION_STRING "1.0.0beta1"

struct thread_context;

// The stream tag stores the layout in bits 0-1, ByteDelta in bit 2 and the encoding in bits 3-5.
enum {
  BLOSC2LZ_EXTENDED_LZ = 0, BLOSC2LZ_PALETTE = 1,
  BLOSC2LZ_SPARSE = 2, BLOSC2LZ_PLANES = 3, BLOSC2LZ_SEPARATED = 4,
  BLOSC2LZ_NF12 = 5, BLOSC2LZ_NF12_TAG = BLOSC2LZ_NF12 << 3
};

int blosc2lz_compress(struct thread_context* worker, const uint8_t* src, int len,
                      uint8_t* dest, int cap, uint8_t* tmp, uint8_t* scratch);
int blosc2lz_decompress(const uint8_t* src, int size, uint8_t* dest, int len, int typesize,
                        uint8_t* tmp, uint8_t* scratch);

int blosc2lz_choose_shuffle(const uint8_t* src, int len, int typesize, int clevel);
bool blosc2lz_skip_bitshuffle(const uint8_t* src, int len, int typesize, int clevel, uint8_t* scratch);
int blosc2lz_decode_payload(uint8_t tag, const uint8_t* src, int size, uint8_t* dest, int len,
                            int typesize, uint8_t* scratch);
#endif
