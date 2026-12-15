/* Experimental per-stream codec. BSD 3-Clause (see LICENSE.txt). */
#ifndef BLOSC_ADAPT1_H
#define BLOSC_ADAPT1_H

#include "blosc2.h"
#include "blosc2/codecs-registry.h"

bool adapt1_valid_meta(uint8_t meta);
int adapt1_inner_codec(uint8_t meta);
int adapt1_shuffle(uint8_t meta, int typesize);
int adapt1_choose_shuffle(const uint8_t* src, int len, int typesize, int clevel, uint8_t meta);
bool adapt1_skip_bitshuffle(const uint8_t* src, int len, int typesize, int clevel,
                            uint8_t meta, uint8_t* scratch);
const uint8_t* adapt1_filter(const uint8_t* src, int len, int planes, int clevel,
                             uint8_t meta, int shuffle, uint8_t* tmp, uint8_t* tag);
int adapt_decode(const uint8_t* src, int n, uint8_t* dest, int len, int planes,
                 uint8_t meta, bool adapt2, int* layout, uint8_t* tmp, bool* fuse_delta);
int adapt1_finish(const uint8_t* src, uint8_t* dest, int len, int typesize,
                  int shuffle, bool fuse_delta, uint8_t* scratch);
#endif
