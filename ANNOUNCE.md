# Announcing C-Blosc2 3.10.0
A fast, compressed, and persistent binary data store library for C.

## What is new?

The main highlight in C-Blosc2 3.10.0 is **Blizz 1.0.0beta1**, a new built-in
adaptive codec, along with full big-endian support, faster decompression, and
several stability and portability fixes:

- **Blizz 1.0.0beta1** (`BLOSC_BLIZZ`, `"blizz"`): a new opt-in built-in codec
  that automatically adapts to each block's data—combining shuffle, delta,
  bitshuffle, LZ, entropy coding, and lossless `bfloat16` packing—with no
  external dependencies or plugins required. Benchmarks and design notes are in
  [bench/blizz.md](https://github.com/Blosc/c-blosc2/blob/main/bench/blizz.md).
- **Big-endian support** (#467): Blosc2 chunks and frames are now fully
  portable between little-endian and big-endian systems, backed by automated
  `s390x` testing in CI.
- **Faster compression and decompression**: updated BloscLZ to 2.7.2, improved
  parallel decompression load balancing across threads, and refined automatic
  block sizing for BloscLZ, LZ4, and Blizz.
- **Security, stability, and portability**: fixed bounds-checking issues in
  metalayer handling (#898, #908), made the core `blosc/` sources buildable
  without `plugins/` (#907), improved support for OpenBSD, Android, Cygwin,
  and CMake consumers, and added an LZ4 dictionary example.

Thanks to our external contributors **Farkhalit Rida** (@fr-manvi),
**Billy Robert O'Neal III** (@BillyONeal), **H. Joe Lee** (@hyoklee), and
**Lance Uymatiao** (@lanceu0128).

For more info, see the release notes in:

https://github.com/Blosc/c-blosc2/blob/main/RELEASE_NOTES.md

## What is it?

Blosc2 is a high-performance data container optimized for binary data.
Blosc2 is the next generation of Blosc, an
[award-winning library](https://www.blosc.org/posts/prize-push-Blosc2)
that has been around for almost two decades trying to make things lighter :-)

Blosc2 expands the capabilities of Blosc by providing a higher level
container that is able to store many chunks on it (hence the super-chunk name).
It supports storing data on both memory and disk using the same API.
Also, it adds more compressors and filters.

## Download sources

The github repository is over here:

https://github.com/Blosc/c-blosc2

Blosc is distributed using the BSD license, see LICENSE.txt
for details.

## Mailing list

There is an official Blosc mailing list at:

blosc@googlegroups.com
https://groups.google.com/g/blosc


Enjoy Data!
- The Blosc Development Team
