# Announcing C-Blosc2 3.9.2
A fast, compressed, and persistent binary data store library for C.

## What is new?

C-Blosc2 3.9.2 is a hot-fix release addressing an environment-dependent
prefetch test failure reported in Debian's Salsa CI.

- The warm-cache read-count check in `test_b2nd_prefetch` is now diagnostic
  by default. Cache residency and the ability to query it depend on the
  environment, and redundant prefetch reads are valid fallback behavior.
- Controlled runners can retain strict efficiency checking by setting
  `BLOSC_TEST_PREFETCH_CACHE_EFFICIENCY=1`.
- Data-correctness and concurrency checks remain mandatory.

There are no library implementation, public API, ABI, or on-disk format
changes in this release.

Thanks to **Antonio Valentino** ([@avalentino](https://github.com/avalentino))
for reporting the Debian CI failure
([#896](https://github.com/Blosc/c-blosc2/issues/896)).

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
