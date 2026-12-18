/* Copyright (c) 2026 Blosc Development Team. BSD 3-Clause. */
#include "blizz-nf12.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(x)                                                                                             \
  do {                                                                                                       \
    if (!(x)) {                                                                                              \
      fprintf(stderr, "line %d: %s\n", __LINE__, #x);                                                        \
      return 1;                                                                                              \
    }                                                                                                        \
  } while (0)
int main(void) {
  /* Eight little-endian 1.0 words. Base 112 wins the tie. */
  uint8_t input[330], encoded[330], decoded[330];
  for (int i = 0; i < 165; ++i) {
    input[2 * i] = 0x80;
    input[2 * i + 1] = 0x3f;
  }
  const uint8_t golden[] = {1, 112, 63, 63, 63, 63, 128, 128, 128, 128, 128, 128, 128, 128};
  CHECK(nf12_encode(input, 16, encoded, sizeof(encoded)) == 14);
  CHECK(!memcmp(golden, encoded, 14));
  CHECK(nf12_encode(input, 16, encoded, 13) == 0);
  /* Force every possible bit pattern into a mostly regular block. The input
   * includes all NaN payloads, signed zero, subnormals and a verbatim tail. */
  for (unsigned w = 0; w <= 65535; ++w) {
    input[0] = (uint8_t)w;
    input[1] = (uint8_t)(w >> 8);
    input[328] = input[0];
    input[329] = input[1];
    int n = nf12_encode(input, sizeof(input), encoded, sizeof(encoded));
    CHECK(n > 0 && nf12_decode(encoded, n, decoded, sizeof(decoded)) == sizeof(decoded));
    CHECK(!memcmp(input, decoded, sizeof(input)));
  }
  nf12_block b;
  int n = nf12_encode(input, sizeof(input), encoded, sizeof(encoded));
  CHECK(n > 0 && nf12_open(&b, encoded, n, sizeof(input)) == 0 && b.nescapes == 1);
  memset(encoded + 6, 255, 4);
  CHECK(nf12_decode(encoded, n, decoded, sizeof(input)) < 0);
  CHECK(nf12_decode(encoded, n - 1, decoded, sizeof(input)) < 0);
  encoded[0] = 255;
  CHECK(nf12_decode(encoded, n, decoded, sizeof(input)) < 0);
  /* Pin the window with groups spanning exponent codes 112..127.  An
   * all-positive group at its base would otherwise encode the zero marker. */
  for (int i = 0; i < 165; ++i) {
    unsigned word = (i < 8 || i % 2 == 0 ? 112u : 127u) << 7;
    input[2*i] = (uint8_t)word;
    input[2*i+1] = (uint8_t)(word>>8);
  }
  n = nf12_encode(input, sizeof(input), encoded, sizeof(encoded));
  CHECK(n > 0 && nf12_open(&b, encoded, n, sizeof(input)) == 0);
  CHECK(b.base == 112 && b.nescapes == 1 && nf12_load32(b.groups) == 0);
  CHECK(nf12_decode(encoded, n, decoded, sizeof(input)) == sizeof(input));
  CHECK(!memcmp(input, decoded, sizeof(input)));
  memset(input, 0, sizeof(input));
  CHECK(nf12_encode(input, sizeof(input), encoded, sizeof(encoded)) == 0);
  /* A complete exponent window pins the base. Exercise every sign pairing,
   * distinct lane payloads and an unaligned group followed by a raw tail. */
  const uint8_t mixed[] = {0, 0x03, 0x38, 0x85, 0xb8, 0x0b, 0xb9, 0x8d, 0x39, 0x47,
                           0x3e, 0xce, 0x3e, 0x7e, 0xbf, 0xff, 0xbf, 0x00, 0x80};
  const uint8_t packed[] = {1, 112, 0x40, 0x89, 0x36, 0xff, 3, 0x85,
                            11, 0x8d, 0x47, 0xce, 0x7e, 0xff, 0, 0x80};
  memset(encoded, 0xa5, sizeof(encoded));
  n = nf12_encode(mixed + 1, sizeof(mixed) - 1, encoded + 1, sizeof(packed));
  CHECK(n == (int)sizeof(packed));
  CHECK(!memcmp(encoded + 1, packed, sizeof(packed)));
  CHECK(encoded[0] == 0xa5 && encoded[1 + sizeof(packed)] == 0xa5);

  /* Two mandatory escapes break even at eight groups and save two bytes at nine. */
  for (int off = 0; off < 16; ++off) {
    uint8_t *src = input + off, *dst = encoded + off;
    for (int i = 0; i < 10; ++i) memcpy(src + 16 * i, mixed + 1, 16);
    src[16 * (off % 4) + 1] = src[16 * 7 + 1] = 0;
    CHECK(nf12_encode(src, 128, dst, 128) == 0);
    int raw = 9 * 16 + 2 * (off % 8);
    CHECK(nf12_encode(src, raw, dst, raw - 3) == 0);
    n = nf12_encode(src, raw, dst, raw - 2);
    CHECK(n == raw - 2 && nf12_open(&b, dst, n, raw) == 0 && b.nescapes == 2);
    CHECK(nf12_decode(dst, n, decoded + off, raw) == raw && !memcmp(src, decoded + off, raw));
    dst[1] = 240;
    CHECK(nf12_decode(dst, n, decoded + off, raw) < 0);
  }
  return 0;
}
