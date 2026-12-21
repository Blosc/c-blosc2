# Announcing C-Blosc2 3.10.1
A fast, compressed, and persistent binary data store library for C.

## What is new?

C-Blosc2 3.10.1 is a maintenance and bug-fix release improving tiled B2ND
write performance with Blizz, fixing alignment and memory-safety bugs, and
improving `pkg-config` support for static builds:

- **Parallel Blizz block assembly for tiled B2ND writes**: tiled B2ND writes
  using Blizz (including large partial updates) now assemble blocks in
  parallel with no change to the stored format.
- **Strict-alignment fix for lazychunk trailers** (#910): use `memcpy` when
  writing lazychunk trailer fields in `frame_get_lazychunk()`, fixing
  `SIGBUS` crashes on strict-alignment RISC-V systems.
- **Use-after-free fix in `ndcell` and `ndmean` filters** (#911): log invalid
  `blockshape` diagnostics before freeing the buffer.
- **Static `pkg-config` metadata in `blosc2.pc`** (#902): populate private
  static link dependencies when `BUILD_STATIC=ON` and use `libblosc2` for
  MSVC static-only builds.

There are no public API, ABI, or on-disk format changes in this release.

Thanks to our external contributors **Billy Robert O'Neal III**
(@BillyONeal), **SunBlack** (@SunBlack), **carlos** (@carlosqwqqwq), and
@requirebuzz.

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
