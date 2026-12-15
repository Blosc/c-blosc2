/* Experimental unsplit adaptive codec. BSD 3-Clause (see LICENSE.txt). */
#ifndef BLOSC_ADAPT2_H
#define BLOSC_ADAPT2_H

#include "blosc2.h"

struct thread_context;

// Bits 0-2 retain Adapt1's layout and ByteDelta flags. Codec 1 is BloscLZ.
enum {
  ADAPT2_BLOSC2LZ = 3, ADAPT2_PALETTE = 4, ADAPT2_SPARSE = 5,
  ADAPT2_PLANES = 6, ADAPT2_SEPARATED = 7
};

int adapt2_compress(struct thread_context* worker, const uint8_t* src, const uint8_t* filtered,
                    int len, uint8_t* dest, int cap, uint8_t* tmp, uint8_t* scratch);
int adapt2_decode_payload(uint8_t tag, const uint8_t* src, int size, uint8_t* dest, int len,
                          int typesize, uint8_t* scratch);
#endif
