/* Blizz adaptive block codec. BSD 3-Clause (see LICENSE.txt). */
#ifndef BLOSC_BLIZZ_H
#define BLOSC_BLIZZ_H

#include "blosc2.h"

#define BLIZZ_VERSION_STRING "1.0.0beta1"

struct thread_context;

// The stream tag stores the layout in bits 0-1, ByteDelta in bit 2 and the encoding in bits 3-5.
enum {
  BLIZZ_EXTENDED_LZ = 0, BLIZZ_PALETTE = 1,
  BLIZZ_SPARSE = 2, BLIZZ_PLANES = 3, BLIZZ_SEPARATED = 4,
  BLIZZ_NF12 = 5, BLIZZ_NF12_TAG = BLIZZ_NF12 << 3
};

int blizz_compress(struct thread_context* worker, const uint8_t* src, int len,
                   uint8_t* dest, int cap, uint8_t* tmp, uint8_t* scratch);
int blizz_decompress(const uint8_t* src, int size, uint8_t* dest, int len, int typesize,
                     uint8_t* tmp, uint8_t* scratch);

int blizz_choose_shuffle(const uint8_t* src, int len, int typesize, int clevel);
bool blizz_skip_bitshuffle(const uint8_t* src, int len, int typesize, int clevel, uint8_t* scratch);
int blizz_decode_payload(uint8_t tag, const uint8_t* src, int size, uint8_t* dest, int len,
                         int typesize, uint8_t* scratch);
#endif
