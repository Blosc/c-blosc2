# Announcing C-Blosc2 3.9.1
A fast, compressed, and persistent binary data store library for C.

## What is new?

C-Blosc2 3.9.1 is a performance, robustness, and portability release, with
faster BloscLZ compression and decompression, stricter frame-size validation,
and improved Cygwin and CMake integration.

- Updated BloscLZ to 2.7.1, with smaller hash tables at high compression
  levels, faster short matches and literal copies, improved entropy probing,
  and a fused literal-match decompression loop.
- Reject malformed frame compressed sizes that are negative or would
  overflow header-size arithmetic, including in empty and variable-length
  frames.
- Fixed Cygwin builds where `mincore()` is unavailable, ensured fetched
  zlib-ng remains static in shared-library parent projects, and preserved
  the parent's `BUILD_TESTING` cache setting (#895).
- Added a dedicated Cygwin GCC build-and-test CI job.

There are no public API, ABI, or on-disk format changes in this release.

Special thanks to **Farkhalit Rida** ([@fr-manvi](https://github.com/fr-manvi))
for the frame-size validation fixes
([#889](https://github.com/Blosc/c-blosc2/pull/889)), and **H. Joe Lee**
([@hyoklee](https://github.com/hyoklee)) for the Cygwin and parent-project
build fixes ([#895](https://github.com/Blosc/c-blosc2/pull/895)).

For more info, see the release notes in:

https://github.com/Blosc/c-blosc2/blob/main/RELEASE_NOTES.md

## What is it?

Blosc2 is a high-performance data container optimized for binary data.
Blosc2 is the next generation of Blosc, an
[award-winning library](https://www.blosc.org/posts/prize-push-Blosc2)
that has been around for more than a decade.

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
