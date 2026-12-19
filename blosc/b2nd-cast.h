/* Copyright (c) 2026 Blosc Development Team. BSD 3-Clause. */
#ifndef B2ND_CAST_H
#define B2ND_CAST_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

extern const char b2nd_numeric_kinds[];
size_t b2nd_numeric_width(int dtype);
size_t b2nd_storage_width(unsigned t, char *kind);
bool b2nd_cast_numeric(const uint8_t *src, uint8_t *dst, size_t count, char kind, int width,
                       char target, int dest_width);
unsigned b2nd_convert_panel(uint8_t *panel, size_t count, char kind, int width, bool swap,
                            char target, int dest_width, bool conjugate);
#endif
