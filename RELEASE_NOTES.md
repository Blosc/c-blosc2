Release notes for C-Blosc2
==========================

Changes from 4.0.0.alpha1 to 4.0.0.alpha2
=========================================

#XXX version-specific blurb XXX#

Changes from 3.x to 4.0.0.alpha1
================================

This first 4.0 alpha is a source release for testing. The 3.x series
remains the stable line. The new APIs and formats may change during
the alpha cycle.

* **ABI change.** The layouts of `blosc2_cparams` and `blosc2_dparams` have
  changed. The shared library's `SOVERSION` increases from 10 to 11.
  Rebuild applications and plugins against the 4.0 headers and library.
  Start with `BLOSC2_CPARAMS_DEFAULTS` and `BLOSC2_DPARAMS_DEFAULTS` when
  setting individual options.

* **Native stores.** Use `stores.h` to keep key/value pairs in a super-chunk
  with EmbedStore, manage a flat dictionary with DictStore or traverse a
  hierarchy with TreeStore. DictStore and TreeStore support memory,
  `.b2d` directories and `.b2z` archives. TreeStore also provides borrowed
  subtree views and a walker for visiting groups and leaves.

* **Optional B2ND compute engine.** Configure with `-DBLOSC2_BUILD_COMPUTE=ON`
  for MiniExpr-backed expressions, reductions, numerical constructors,
  random sampling, grouping and matrix products. Standalone builds default
  to compression and storage. Check `BLOSC2_HAVE_COMPUTE` in `b2nd.h` or
  call `b2nd_exec_available()` at runtime.

* **Array operations.** Read selected fields and rows, sort values stably,
  compare UTF-8 data and run grouped reductions. Compute builds support
  PCG64 distributions, norms, matrix products and general contractions.
  The execution API in `b2nd_exec.h` is at revision 2. See the
  [developer notes](README_DEVELOPERS.md) for MiniExpr, BLAS and
  experimental Metal build options.

* **Secondary compression and wrapping.** Set `blosc2_cparams.second_codec`
  to try a second compression pass with BloscLZ, LZ4, LZ4HC, zlib or Zstd.
  The writer keeps the second pass only when it reduces the whole chunk.
  Registered outer codecs can also wrap regular and variable-length blocks.

* **File compatibility.** The 4.0 reader supports existing 3.x chunks and
  frames. Chunks that use secondary compression or wrapping require chunk
  format v7 and their frames require frame format v4. Keep both options
  disabled when writing data for 3.x readers. See the
  [chunk](specs/README_CHUNK_FORMAT.rst) and
  [frame](specs/README_CFRAME_FORMAT.rst) specifications.

Changes from 3.10.0 to 3.10.1
=============================

This is a maintenance and bug-fix release. There are no public API, ABI, or
on-disk format changes.

* **Parallel Blizz block assembly for tiled B2ND writes**. Assemble Blizz
  blocks in parallel during tiled B2ND writes, including large partial
  updates, while preserving untouched bytes on partial writes. The stored
  format is unchanged.
* **Strict-alignment fix for lazychunk trailers** (#910). Use `memcpy`
  instead of direct pointer casts when writing `nchunk` and `offset` in
  `frame_get_lazychunk()`, avoiding undefined behavior and `SIGBUS` on
  strict-alignment architectures such as RISC-V without `Zicclsm`.
* **Fix use-after-free in `ndcell` and `ndmean` error logging** (#911).
  Log invalid `blockshape` values before freeing `blockshape` in the
  forward and backward paths of the `ndcell` and `ndmean` filters, and add
  regression tests.
* **Complete `blosc2.pc` metadata for static builds** (#902). Populate
  `Requires.private` and `Libs.private` for external codecs and system
  libraries when static libraries are built (leaving them empty for
  shared-only builds), and emit `-llibblosc2` for MSVC static-only
  installs.

Thanks to our external contributors:

* **Billy Robert O'Neal III** ([@BillyONeal](https://github.com/BillyONeal))
  and **SunBlack** ([@SunBlack](https://github.com/SunBlack)) for the
  `blosc2.pc` static dependency and MSVC library-name fixes
  ([#902](https://github.com/Blosc/c-blosc2/pull/902)).
* **carlos** ([@carlosqwqqwq](https://github.com/carlosqwqqwq)) for the
  strict-alignment lazychunk trailer fix
  ([#910](https://github.com/Blosc/c-blosc2/pull/910)).
* **[@requirebuzz](https://github.com/requirebuzz)** for fixing the
  use-after-free in `ndcell` and `ndmean` error trace logging
  ([#911](https://github.com/Blosc/c-blosc2/pull/911)).

Changes from 3.9.2 to 3.10.0
============================

* **Blizz 1.0.0beta1** is a new opt-in adaptive built-in codec (`BLOSC_BLIZZ`,
  `"blizz"`, codec ID 6, chunk format 5, version 1). It chooses byte shuffle,
  byte shuffle with ByteDelta, or bitshuffle per block, supports extended LZ
  tokens, sparse/separated/palette/plane modes, standalone four-stream
  canonical Huffman coding (with runtime x86-64 BMI2 dispatch), and lossless
  BF16 packing (NF12) at levels 1–5. It works without Zstd or plugins and
  requires extended headers, zero metadata, no outer filters, and unsplit
  blocks. See the [Blizz guide](bench/blizz.md) for usage and benchmarks.
  Readers need Blizz support to decompress data written with this codec.
* **Big-endian (`s390x`) support and CI** (#467). Write special-chunk headers
  (`blosc2_chunk_zeros`, `blosc2_chunk_uninit`, `blosc2_chunk_nans`,
  `blosc2_chunk_repeatval`) in little-endian byte order, keep frame chunk
  offsets consistently little-endian on the wire (including special-value
  offsets), decode lazy-chunk `bstarts` with `sw32_()`, fix big-endian
  assumptions in tests and `compat/filegen.c`, and add an
  `Ubuntu GCC s390x (QEMU)` CI job.
* **BloscLZ 2.7.2 and core performance**:
  - Fix reuse of the match table when a worker switches compression levels
    after level 9. The BloscLZ format is unchanged.
  - Speed up BloscLZ decoding of long, short-distance matches.
  - Schedule compressed blocks dynamically during parallel decompression.
  - Size automatic BloscLZ, LZ4, and Blizz blocks in STUNE for parallel
    compression, remembering automatic sizing across context reuse.
* **Self-contained `blosc/` sources without `plugins/`** (#907). Move
  `bytedelta.c` and `bytedelta.h` from `plugins/filters/bytedelta/` to
  `blosc/`, and guard the ZFP plugin header include in `blosc/blosc2.c` with
  `HAVE_ZFP`. Custom or vendored build files that list
  `plugins/filters/bytedelta/bytedelta.c` directly should update the path to
  `blosc/bytedelta.c`.
* **Security and robustness fixes**:
  - Bound metalayer array capacity in `blosc2_meta_add()`,
    `blosc2_vlmeta_add()`, and `b2nd_create_ctx()` to prevent heap buffer
    overflows (#908).
  - Reject `vlmetalayer` content shorter than `BLOSC_MIN_HEADER_LENGTH`
    before parsing its chunk header (#898).
  - Return `-1` and set output pointers to `NULL` in
    `blosc2_get_complib_info()` for unknown compressor names.
* **Portability, packaging, and examples**:
  - Fix builds and tests on OpenBSD: detect `librt` via `BLOSC_HAVE_LIBRT`,
    guard missing `mincore()`, and `msync()` before `ftruncate()` on
    memory-mapped files (#899).
  - Guard `statx()` calls on Android API < 30 (#900).
  - Only define Python-wheel fallback CMake targets in
    `Blosc2Config.cmake.in` when the referenced library files exist (#901).
  - Enable Cygwin CI on pull requests and branch pushes, and fix flaky
    `test_shared_pool` (#905).
  - Add `examples/lz4_dict.c` demonstrating LZ4/LZ4HC dictionary compression
    and persistence (#897), and update `examples/many_compressors.c` to the
    Blosc2 API including Blizz.

Thanks to our external contributors:

* **Farkhalit Rida** ([@fr-manvi](https://github.com/fr-manvi)) for the
  `vlmetalayer` short-content check ([#898](https://github.com/Blosc/c-blosc2/pull/898))
  and metalayer capacity bounds ([#908](https://github.com/Blosc/c-blosc2/pull/908)).
* **Billy Robert O'Neal III** ([@BillyONeal](https://github.com/BillyONeal))
  for the Android `statx()` guard ([#900](https://github.com/Blosc/c-blosc2/pull/900))
  and CMake config target guards ([#901](https://github.com/Blosc/c-blosc2/pull/901)).
* **H. Joe Lee** ([@hyoklee](https://github.com/hyoklee)) for the OpenBSD
  build fixes ([#899](https://github.com/Blosc/c-blosc2/pull/899)) and
  `test_shared_pool` fix ([#905](https://github.com/Blosc/c-blosc2/pull/905)).
* **Lance Uymatiao** ([@lanceu0128](https://github.com/lanceu0128)) for the
  LZ4/LZ4HC dictionary example ([#897](https://github.com/Blosc/c-blosc2/pull/897)).

Changes from 3.9.1 to 3.9.2
===========================

This hot-fix release addresses an environment-dependent test failure in
downstream builds. There are no library implementation, public API, ABI,
or on-disk format changes.

* **Portable prefetch tests**. Make the warm-cache read-count assertion in
  `test_b2nd_prefetch` diagnostic by default: cache residency and cache-query
  support are environment-dependent, and redundant prefetch reads are a valid
  fallback. Set `BLOSC_TEST_PREFETCH_CACHE_EFFICIENCY=1` to enforce the check
  on controlled runners. Data-correctness and concurrency checks remain
  mandatory. This avoids spurious downstream build failures such as those
  reported on Debian's Salsa CI (#896).

Thanks to **Antonio Valentino** ([@avalentino](https://github.com/avalentino))
for reporting the Debian CI failure
([#896](https://github.com/Blosc/c-blosc2/issues/896)).

Changes from 3.9.0 to 3.9.1
===========================

This is a performance, robustness, and portability release. There are no
public API, ABI, or on-disk format changes.

* **BloscLZ 2.7.1 performance improvements**. Speed up compression with
  32 KiB hash tables at levels 7-9, fused loads, faster short-match handling,
  bounded literal copies at all compression levels, and improved entropy
  probing (skipped at level 9). Accelerate decompression with a fused
  literal-match fast loop.
* **Stricter frame-size validation**. Reject negative compressed sizes and
  sizes that would overflow when added to a contiguous frame's header length.
  Validate these fields when parsing headers, including empty and
  variable-length frames, to prevent malformed frames from bypassing bounds
  checks or overflowing later operations.
* **Cygwin and parent-project build fixes**. Avoid calling the unavailable
  `mincore()` on Cygwin; cache residency is treated as unknown instead.
  Always build fetched zlib-ng statically, even when a parent project sets
  `BUILD_SHARED_LIBS=ON`, and disable its tests without forcing the parent's
  `BUILD_TESTING` cache setting off (#895).
* **Cygwin CI coverage**. Add a dedicated Cygwin GCC job that builds with
  Cygwin's CMake and Ninja and runs the test suite.

Thanks to our external contributors:

* **Farkhalit Rida** ([@fr-manvi](https://github.com/fr-manvi)) for the
  frame-size validation fixes ([#889](https://github.com/Blosc/c-blosc2/pull/889)).
* **H. Joe Lee** ([@hyoklee](https://github.com/hyoklee)) for the Cygwin and
  parent-project build fixes ([#895](https://github.com/Blosc/c-blosc2/pull/895)).

Changes from 3.8.0 to 3.9.0
===========================

* **Zstd 1.6.0** (security). Update the bundled/fetched Zstandard to 1.6.0, which
  fixes CVE-2026-124851 (streaming decompression of malformed data could expose
  uninitialized memory) along with several other memory-safety fixes. Upgrading
  is highly recommended. Zstd now disables legacy format support by default.
* **Explicit flush APIs and frame close error propagation**. Add
  `blosc2_schunk_flush()` and `b2nd_flush()` to synchronize pending writes to
  disk and close cached writable handles so delayed I/O errors (such as NFS
  quota exceeded `EDQUOT` or `ENOSPC` reported on `fsync()`/`close()`) can be
  caught explicitly before freeing, and propagate frame close errors from
  `blosc2_schunk_free()` / `b2nd_free()` (#848).
* **BloscLZ micro-optimizations and C99/C11 portability**. Make tagged
  hash-table lookups (`blosclz_htab_get_tagged()`) and short-match repeat-table
  row selection (`blosclz_copy_short_match()`) branchless for faster GCC
  compression and decompression, simplify the far-distance check in
  `blosclz_decompress_impl()`, and fix a declaration-after-label in
  `blosc/blosclz.c` for pre-C23 compilers.
* **Bug fixes**.
  - Preserve `schunk->typesize > 255` when copying super-chunks instead of
    truncating it to `uint8_t` (#890).
  - Deep-copy variable-length metalayers (`vlmetalayers`) when creating `b2nd`
    views to prevent double-free errors (#876).
  - Allow ZFP compressed blocks smaller than 8 bytes when
    `ZFP_BIT_STREAM_WORD_SIZE < 64` (#893).

Changes from 3.7.0 to 3.8.0
===========================

* **BloscLZ 2.7.0**. Major compression and decompression speedups on x86-64
  (SSE2/SSSE3/AVX2) and ARM64 (NEON): 6-byte hashing, bounded head/tail probe,
  low-level hash table floor, early-exit entropy probe, exponential skip ramp,
  hoisted prevhash, backward match extension, bulk literal copies, NEON match
  and run detection (also in `get_run()`), 2/4-byte pattern broadcast, and
  `pshufb`/NEON fast match copying.
* **Faster fused SHUFFLE+BYTEDELTA**. Add AVX2 implementation, optimize x86-64
  SSE2/SSSE3/AVX2 backward paths, accelerate ARM64 NEON backward decoding with
  record-parallel prefix sums, add a zero-high-planes fast path, and fix
  missing `shuffle_bytedelta_neon_*` symbols on non-Apple ARM64 builds (#883).
* **Lower threading and hot-path overhead**. Run worker `tid 0` directly on the
  calling thread, spawn `nthreads - 1` workers in the shared thread pool, skip
  redundant wakeups, guard the POSIX shared thread pool under `!_WIN32` for
  MSVC, reuse thread-local scratch buffers in `schunk_compress_store()`, remove
  hot-path `BLOSC_TRACE_INFO` calls in the disposable prefilter loop, and use
  `clock_gettime()` on macOS while skipping unused compression timestamps.
* **ZFP buffer bounds fix and build option**. Check compressed size against
  `output_len` (and reject `output_len <= 0`) before copying in
  `zfp_acc_compress`, `zfp_prec_compress`, and `zfp_rate_compress`, fixing a
  heap buffer overflow especially visible with 8-bit ZFP bitstream word size
  (#887, #888). Add `PREFER_EXTERNAL_ZFP` CMake option for parity with
  `PREFER_EXTERNAL_{LZ4,ZLIB,ZSTD}` (#886).
* **Portability fixes**. Mark `print_error()` in `include/blosc2.h` as
  `static inline` so unoptimized GCC builds of shared libraries/plugins do not
  emit spurious undefined `_blosc2_error_string` references (#884). Fall back
  to `dup()` + `FD_CLOEXEC` in `frame.c` and `prefetch.c` when
  `F_DUPFD_CLOEXEC` is unavailable at compile time or rejected with `EINVAL` at
  runtime (#885).

Changes from 3.6.2 to 3.7.0
===========================

* **Faster shuffle and bitshuffle**. Speed up shuffle and unshuffle for 2-, 4-,
  8-, and 16-byte elements on NEON, SSE2, and AVX2. Accelerate bitshuffle and
  bitunshuffle with SIMD, including a bitshuffle fast path for constant
  byte-plane prefixes. Enable fused SHUFFLE+BYTEDELTA by default and extend
  it to SSSE3 and 2-byte groups.
* **BloscLZ 2.6.0**. Improve match finding on periodic filtered data, reuse
  worker-local hash tables, and enable decoder fast paths on ARM64 and AMD64.
* **Less worker setup and synchronization**. Reuse compression state for
  independent blocks with bundled LZ4, and claim the next block while reserving
  compressed output to reduce scheduler lock acquisitions.
* **Full-write prefilters**. The new `blosc2_set_prefilter_full_write()` lets a
  compression context skip zero-initializing prefilter output when the callback
  writes every byte it returns, including padding. Existing prefilters still
  receive zeroed output by default. B2ND slice gathering uses the opt-in for
  fully overwritten blocks.
* **Safer chunk decoding**. Validate the stored size of special-value chunks
  against the supplied buffer even when the lazy flag is set (#881). Size
  worker scratch buffers for both the block size and element width, and handle
  allocation failures so later jobs can retry (#882).

Changes from 3.6.1 to 3.6.2
===========================

* Update bundled LZ4 from 1.10.0 to 1.11.1.

Changes from 3.6.0 to 3.6.1
===========================

This is a bugfix and performance release that optimizes read-ahead prefetching
for memory-mapped frames on GPFS (IBM Storage Scale), avoiding page faults by
populating mappings with `madvise(MADV_POPULATE_READ)` on Linux.

* **Prefetching on GPFS via memory mapping population**: For frames read through
  the mmap I/O backend (`BLOSC2_IO_FILESYSTEM_MMAP`) on GPFS, read-ahead threads now
  populate the mapping directly using `madvise(MADV_POPULATE_READ)` (Linux >= 5.14)
  instead of `read()`. Because GPFS caches read data in its internal pagepool rather
  than the kernel page cache, populating the mapping avoids costly page faults and
  speeds up multi-dimensional slice reads by 1.10x–1.34x (#880).

* **Cached filesystem type checks**: Filesystem type queries via `statx()` are now
  cached per thread across the last 4 accessed devices. This avoids redundant
  `fstatfs()` RPC roundtrips to servers on remote filesystems such as NFS, preventing
  I/O latency regressions on cached patch reads (#880).

* **Kernel `MADV_POPULATE_READ` runtime detection**: Added a one-time per-process probe
  to verify kernel support for `MADV_POPULATE_READ`. When unsupported (Linux < 5.14),
  read-ahead threads safely fall back to reading chunks without issuing superfluous
  page-cache queries via `cachestat()` (#880).

* **New `BLOSC_PREFETCH_POPULATE` environment variable**: Setting
  `BLOSC_PREFETCH_POPULATE=1` forces memory-mapped frame prefetching to populate
  mappings via `madvise(MADV_POPULATE_READ)` across all filesystems, while `0`
  disables it completely (#880).

* **Fixed test build under Clang on Linux**: Defined `_GNU_SOURCE` in
  `tests/b2nd/test_b2nd_prefetch.c` so `madvise()` is exposed when building with Clang
  under `-D_XOPEN_SOURCE=600` (#880).

Changes from 3.5.0 to 3.6.0
===========================

This minor release delivers significant improvements across robustness, concurrency,
multiprocess safety, and performance. Highlights include full fork() safety for shared
thread pools and reader caches, race-free lazy initialization of the library and plugins,
hardening of frame parsing and orthogonal selections against corrupt or malicious inputs,
consistent frame serialization preserving stored chunks across all storage layouts,
a new b2nd sub-box slice extraction API (`b2nd_get_slice_cbuffer_into()`), and widespread
SIMD and memory-allocation optimizations.

* **New public APIs**:
  - `b2nd_get_slice_cbuffer_into()`: Extracts an ND slice directly
    into a sub-box of an existing, larger C-order destination buffer (e.g. for batch slots,
    padded arrays, or multi-channel buffers) without zeroing surrounding memory or allocating
    temporaries (#845).
  - `blosc2_schunk_insert_buffer()` and `blosc2_schunk_update_buffer()`: Insert or update
    uncompressed data into a super-chunk directly, reusing the calling thread's compression
    buffers instead of allocating per-chunk temporaries (#868).
  - `blosc2_schunk_begin_updates()` and `blosc2_schunk_end_updates()`: Bracket multiple chunk
    modifications into a single atomic pass, taking an exclusive lock and compacting any freed
    frame space in one efficient pass (#858).

* **Behaviour change: serializing keeps the chunks as stored, also with a
  postfilter.**  `blosc2_schunk_to_buffer()`, `blosc2_schunk_to_buffer_alloc()`,
  `blosc2_schunk_to_file()`, `blosc2_schunk_append_file()`, `b2nd_to_cframe()`,
  `b2nd_save()` and `b2nd_save_append()` now write the chunks as they are stored
  for every storage.  Before, they wrote the postfilter's output for a
  super-chunk with a postfilter unless it was an in-memory contiguous frame
  (`b2nd_save()` always did), so the result depended on the storage and the
  function, and setting the postfilter again on the loaded super-chunk applied
  it twice.  Code that loads such a frame without setting the postfilter again
  now reads the stored values instead of the postfiltered ones.  To serialize
  the postfiltered values, serialize a `blosc2_schunk_copy()` (or `b2nd_copy()`)
  of the super-chunk, which applies the postfilter as before (except for
  super-chunks with variable-length blocks, whose chunks are always copied as
  they are).  Super-chunks without filters give the same frames as before, and
  with a prefilter or a postfilter, serializing no longer decompresses and
  recompresses every chunk, which makes it much faster (#858).

* **Robustness & Frame Validation**:
  - Fixed a critical out-of-bounds indexing and buffer validation vulnerability in
    `b2nd_get_orthogonal_selection()` and `b2nd_set_orthogonal_selection()`. Negative
    indices and indices equal to array shape are now rejected, and buffer dimensions
    and sizes are properly validated against stride overflows (#864).
  - Prevented segmentation faults (SEGV) when copying damaged frames where chunk loading
    aborts mid-way: chunk pointers are now calloc'd and checked so the error path
    frees only allocated chunks (#869).
  - Hardened frame reading against corrupted/damaged files: fixed improper freeing
    of mmap buffers in `read_lazy_chunk_bytes()`, prevented NULL pointer dereferences
    in `frame_get_lazychunk()` on incomplete reads, validated block sizes against chunk
    bounds, checked for 64-bit stride arithmetic overflows, and rejected b2nd metalayers
    that contradict super-chunk chunk counts (#871).
  - Prevented null-pointer dereferences and crashes when dynamically loading broken
    or incomplete filter, codec, or tuner plugins (#873).
  - Fixed resource leaks on error paths of `blosc2_create_cctx()` and
    `blosc2_create_dctx()`: contexts, preparams, postparams, and mutexes are now
    reliably freed when initialization fails (#868).
  - Isolated variable-length metalayer (`vlmetalayer`) contents from compression/decompression
    filters: prefilters and postfilters now run only on user chunk data, never modifying
    metalayers (#857).

* **Concurrency, Thread Safety & Fork Safety**:
  - Initialized the library and dynamic plugins in a thread-safe manner, eliminating races,
    deadlocks, and segfaults when worker threads make their first Blosc calls concurrently without
    prior `blosc2_init()`: `blosc2_init()`, `blosc2_destroy()`, and `fork()` now synchronize under
    a statically initialized lock with acquire/release barriers, dynamic plugins are loaded exactly
    once under a plugin lock, and `blosc2_list_compressors()` returns an immutable compile-time
    constant (#875).
  - Ensured thread-safe lazy initialization of shuffle/bitshuffle implementations across
    multiple threads using `pthread_once()` / `InitOnceExecuteOnce()` (#872).
  - Added full fork() safety for shared thread pools: child processes cleanly abandon parent
    thread pools and start with an empty registry and new epoch, preventing hangs or crashes
    when workers are accessed in forked children (#852).
  - Synchronized reader cache access across `fork()`: reader cache lock is held across `fork()`
    to prevent handle corruption in parent and child processes (#852).
  - Isolated read-ahead threads per slice: each concurrent slice read receives its own share
    of prefetch threads, avoiding worker thread starvation (#854).
  - Cached unused thread pools across context destructions in `release_thread_backend()`
    (retaining up to 2 pools), eliminating repeated thread spawn/join overhead in workloads
    using short-lived contexts such as single-call Python decompressions (#865).
  - Resolved a lock contention regression introduced in 3.5.0 in `parallel_blosc()`:
    workers are now woken with `pthread_cond_broadcast()` after unlocking the pool mutex,
    restoring multi-threaded scaling on small workloads with few blocks (#878).
  - Dropped unused `idle_cv` condition variable in shared thread pools to eliminate a
    ThreadSanitizer data race (#859).

* **Performance & SIMD Optimizations**:
  - Accelerated run-length detection in `get_run()` by comparing 64 bytes per iteration
    with SSE2 and ARM NEON intrinsics, yielding 5.5%–8% faster compression on repetitive
    data while eliminating an unaligned pointer cast (#874).
  - Vectorized the final transposition step of bitunshuffle for 1-byte and 2-byte
    elements using AVX-512, AVX2, and SSE2 bit-matrix transpositions, accelerating
    bitunshuffle for small element sizes (#867).
  - Optimized bitshuffle memory usage by reusing the thread context scratch buffer (`tmp4`)
    instead of allocating and freeing a temporary buffer per block, eliminating heap trimming
    and minor page faults (#860).
  - Merged contiguous trailing dimensions in orthogonal selection copies (`copy_block_buffer_data()`),
    accelerating channels-last image selections (e.g. `(1, 128, 128, 3)` uint8 blocks) by ~4.7x (#861).
  - Merged contiguous dimensions in b2nd box copies (`b2nd_copy_buffer2()`) and zeroing
    (`b2nd_zero_box()`), replacing multidimensional loops with single `memcpy`/`memset` runs (#851).
  - Accelerated short row copies in `b2nd_copy_buffer2()`: rows up to 64 bytes are copied
    with fixed-size moves without `memcpy()` overhead, unified across up to 16 dimensions (#846).
  - Skipped decompression of zero and uninitialized special chunks in b2nd slice reads, directly
    zeroing destination boxes (or entire slice with `memset` when >= 25% zeros) (#844).
  - Improved slice memory efficiency in `b2nd_get_slice()` by reusing the thread-local
    scratch buffer (`blosc2_tmp_malloc`/`blosc2_tmp_free`), avoiding repeated malloc/free
    cycles and glibc page fault thrashing (#866).
  - Kept serial `thread_context` per OS thread instead of reallocating it per context (#849).
  - Reused chunk compression buffers across writes in `compress_chunks_into_frame()` (#850).
  - Closed frame slice holes once across the entire write instead of per chunk (#847).
  - Optimized prefetch cache checking: check only needed blocks of partly read chunks for
    page-cache residency, eliminating residency check overhead for cached slices (#862).
  - Streamlined frame file opening: open with `fstat()` to avoid `SEEK_END` seeks, request
    head and tail hints upon opening with prefetch, and skip advisory start hints on unmapped
    stdio frame files (#853, #877).

* **Documentation & Examples**:
  - Added examples demonstrating `blosc2_schunk_insert_buffer()` and `blosc2_schunk_update_buffer()` (#855).
  - Added examples demonstrating `blosc2_schunk_begin_updates()` and `blosc2_schunk_end_updates()` (#856).
  - Documented open-time hints in `blosc2_set_prefetch()` (#853).

Changes from 3.4.1 to 3.5.0
===========================

This minor release introduces new APIs and delivers major performance enhancements,
particularly for frame slicing, serialization, read-ahead prefetching, and I/O
handling on local disks and NFS, alongside bug and leak fixes.

* Open frames through Windows file symlinks even when CRT path metadata reports
  a zero size; validate and cache the size of the opened target instead.

* **Read-ahead for slices of frames on disk**, off by default: with
  `blosc2_set_prefetch(nthreads, max_ahead, piece_size)` (or the
  `BLOSC_PREFETCH` environment variable), `b2nd_get_slice_cbuffer()`,
  `b2nd_get_slice()`, `b2nd_get_orthogonal_selection()` and
  `blosc2_schunk_get_slice_buffer()` read the chunks a slice needs and that
  are not in the page cache with a few background threads, in pieces of at
  most `piece_size` bytes (1 MiB by default) and in the order they decompress
  them, at most `max_ahead` bytes ahead, and decompress each chunk as soon as
  it is in.  Of chunks that a slice of an array covers only in part, only the
  blocks it needs are read (after the chunk's header).  Without it every block
  of a cold slice is a synchronous read of at most the kernel's read-ahead
  window, which on network file systems is one round trip each.  Cold patches
  of 3D images on NFS got 3-5x faster, on a local NVMe disk 1.5-3x.  See
  `README_THREADED.rst` for which settings to use.  POSIX only (Linux, macOS);
  a no-op on Windows.
* **New `blosc2_schunk_to_buffer_alloc()`**: serializes a super-chunk into a
  contiguous frame in memory that the caller provides through a callback,
  called once with the exact length (e.g. the final `bytes` object of a
  binding), which saves copying the frame afterwards.  Unless the super-chunk
  already is an in-memory frame, the frame is written there in place.  It is
  the same frame that `blosc2_schunk_to_buffer()` returns.
* **New `blosc2_schunk_get_chunk_range()`**: where a chunk of a super-chunk in
  a contiguous frame on disk is in its file (offset and size), from the frame
  header and the chunk index, so that callers can read or prefetch the chunks
  they need themselves.
* **The shuffle filter no longer slows down 1-byte types**: for
  `typesize == 1` (uint8, int8, bool, ...) a byte shuffle is the identity, but
  the SIMD dispatchers fell back to the generic routine, which copied every
  byte on its own.  With SHUFFLE in the pipeline (the python-blosc2 default)
  this made compression of uint8 data about 2x and decompression about 3.5x
  slower than without a filter.  The filter pipeline now skips a byte shuffle
  of 1-byte elements, and `blosc2_shuffle()`/`blosc2_unshuffle()` copy the
  block in that case.  The compressed format is unchanged.
* **The documentation of `blosc2_schunk_update_chunk()` states who owns the
  chunk**, in the words already used for appending and inserting: with
  `copy=false` the super-chunk owns the chunk only after a successful call;
  after a failed one the caller keeps it and must free it.
* **Faster b2nd slices**: `b2nd_get_slice_cbuffer()` and
  `b2nd_set_slice_cbuffer()` decompress (compress) every chunk that lies in
  the slice and forms one run of the buffer straight into (from) the caller's
  buffer, and a read no longer zeroes the part of the buffer that the slice
  fills.  For chunks read or written in part, the worker threads copy each
  block between the buffer and the block they decode (encode), instead of the
  calling thread going through a chunk-sized scratch.  On Linux, a fresh read
  buffer of 4 MB or more that gets transparent huge pages is prefaulted from
  the calling thread, as threads faulting on the same huge page together spend
  most of the read in the kernel.  With 28 threads, reading a 315 MB array
  went from 41 to 24 ms, a random 128^3 patch from 1.9 to 1.0 ms, and writing
  the whole array from 94 to 75 ms.  `blosc2_schunk_get_slice_buffer()`
  decompresses large parts of chunks with the context threads (half of an
  8 MB chunk: 0.53 to 0.16 ms).
* **Faster frame copies, serialization and saves**: `blosc2_schunk_copy()`
  into a new contiguous frame (behind `blosc2_schunk_to_buffer()` of anything
  but an in-memory frame, `blosc2_schunk_to_file()` and `b2nd_copy()` to a
  file) writes every chunk once, straight from the source, and the offsets,
  header and trailer once at the end, instead of appending the chunks one by
  one; the frames are byte-identical.  Serializing a 315 MB array (241 MB
  compressed) went from 103 to 54 ms (15 ms with
  `blosc2_schunk_to_buffer_alloc()`), saving it to a file from 57 to 45 ms,
  the raw write speed of the disk.
* **Writes to on-disk frames read chunk headers only**: appending, inserting,
  updating and deleting a chunk read whole chunks (a reference chunk for one
  flags byte, the replaced chunk for its sizes, twice for an update); they now
  read the 32-byte chunk headers.  Writing a whole 315 MB array on disk takes
  20-31% less time on local disks and 38% less on NFS.
* **Chunk-sized temporaries are reused**: b2nd slice reads and writes on
  frames, and the chunk reads of on-disk frames, take their buffers from a
  per-thread cache instead of a malloc/free per call, whose memory glibc gave
  back to the kernel each time, so that it was page-faulted in again: 16 slice
  writes on an on-disk array went from 71 to 38 ms.  The cache holds at most
  four buffers of 64 KB to 32 MB and 64 MB per thread; it is freed when the
  thread exits and, for the calling thread, by `blosc2_destroy()`.  Not on
  Windows.
* **Fewer opens on NFS**: opening a frame file with the default backend keeps
  the handle that read its header as the cached reader, and creating one keeps
  the creating handle as the cached writer (and reads through a duplicate of
  it).  Opening costs one OPEN/CLOSE round trip instead of two, creating an
  array 4 RPCs instead of 9.
* **Locked slice reads see one state of the frame**: with locking on,
  `b2nd_get_slice_cbuffer()` and `blosc2_schunk_get_slice_buffer()` hold the
  shared frame lock from the refresh of the shape (counters) to the last chunk
  read, and `b2nd_set_slice_cbuffer()` refreshes under its exclusive lock.
  Before, every chunk access took the lock on its own, so a writer could
  shrink or rewrite the frame in the middle of a read ("nchunk exceeds the
  number of chunks", or chunks of different versions).  Unlocked handles are
  unchanged.
* **Frame offsets are always compressed with typesize 8**: insert, update,
  delete and reorder now pin it as append did.  Frames differ from before
  only when the `BLOSC_TYPESIZE` environment variable is set (they were
  readable either way).
* **Uninitialized chunks read as zeros on every b2nd slice path**: reads of
  part of a chunk made by `b2nd_uninit()` could return stale scratch memory,
  and a partial write into such a chunk stored it around the slice.
* **Fixed chunks with a dictionary that could not be read back**: with
  `use_dict` (LZ4, LZ4HC, ZSTD), data that did not compress was stored as is,
  but the chunk kept the dictionary flag, so decompressing it failed with
  `BLOSC2_ERROR_CODEC_DICT`.  Such chunks are now written without the flag,
  and the ones written before are readable again.  Chunks that compress with
  a dictionary are unchanged.
* **Fixed**: leaks on error paths of `blosc2_schunk_new()` (and of
  `frame_from_schunk()` behind it), `b2nd_empty()` and friends,
  `b2nd_copy()` (which also handed the freed array back), `b2nd_full()`,
  `b2nd_concatenate()`, `blosc2_schunk_set_slice_buffer()` and the extension
  of a b2nd array by `b2nd_resize()`; `frame_delete_chunk()` leaked the new
  offsets chunk on its later error paths, and a failed realloc there lost an
  in-memory frame; `blosc2_schunk_copy()` left a pointer to its own stack in
  the storage it was passed; a recompressing `blosc2_schunk_copy()` padded a
  shorter last chunk with the tail of the previous one; frames without chunks
  `memcpy()`ed a NULL offsets chunk; a masked read that failed before
  decompressing left the block mask on the context, so the next
  decompression skipped blocks (also in a failed orthogonal selection, which
  leaked its buffers too), and `blosc2_set_maskout()` left a freed mask there
  when its allocation failed.
* **Fixed divide-by-zero on slice operations**: in
  `blosc2_schunk_get_slice_buffer()`, `blosc2_schunk_set_slice_buffer()`,
  `frame_get_slice()`, and `frame_set_slice()`, an invalid chunk with
  `chunksize <= 0` caused a floating-point exception (division by zero).
  These functions now validate `chunksize > 0` before computing coordinates
  and safely return `BLOSC2_ERROR_INVALID_PARAM` (#834).
* **CMake modernization and warning cleanup**: silenced CMake policy CMP0218
  warnings and configured `CMAKE_POLICY_VERSION_MINIMUM` to suppress compatibility
  deprecation warnings for bundled third-party subprojects on CMake 3.31+.

Changes from 3.4.0 to 3.4.1
===========================

This is a bugfix release that brings substantial performance improvements for
in-place writes to on-disk contiguous frames (especially on NFS), security and
robustness fixes for sparse frames, fixes for filter pipelines with 3 or more
filters alongside multithreaded DELTA decoding, and an example for sparse
coordinate handling.

* **Faster in-place writes to on-disk contiguous frames, especially on NFS**:
  appending, inserting, updating or deleting a chunk (and so b2nd
  `set_slice`) opened and closed the frame file four times and truncated it on
  every trailer update.  On NFS each close is a synchronous flush to the
  server, which made such writes cost about 20 ms per chunk whatever its size.
  With the default filesystem backend on POSIX, a frame now keeps one writable
  handle open, truncates the file only when the frame got shorter, and checks
  for a replaced file with `statx(STATX_INO)` on Linux, which does not flush
  pending writes.  A chunk write on NFS now costs about 1 ms of I/O; local
  disks gain about 1.4x.  Other NFS clients now see the data when the kernel
  writes it back, or at the latest when the frame is freed, rather than after
  every update; with `BLOSC_LOCKING` it is still flushed when the lock is
  released.  The writable handle comes out of the same budget as the cached
  read handle (`BLOSC_MAX_CACHED_READERS`), so a schunk that has been written
  to can hold two file descriptors.
* **Security fix for sparse (directory) frame chunk reading**:
  `sframe_get_chunk()` and `frame_decompress_chunk()` now validate that the
  chunk's compressed length (`cbytes`) recorded in the chunk header does not
  exceed the actual size of the chunk file on disk.  Previously, a truncated or
  crafted chunk file could cause an out-of-bounds heap read during decompression
  (#822).  Thanks to Mar Dominguez (@mardgez).
* **Fix filter pipeline buffer cycling and multithreaded DELTA decoding**:
  - In `pipeline_forward()`, cycling buffers now strictly alternates between
    thread-local scratch buffers so the caller's read-only input buffer is never
    recycled as a destination buffer when 3 or more filters are active.
    Previously, the 3rd active filter overwrote block 0 of the input buffer,
    corrupting the reference block used by subsequent blocks in the DELTA filter
    (#820).
  - In `pipeline_backward()`, prevented destination buffer aliasing across
    multiple out-of-place backward filters, ensured intermediate buffers are
    copied before in-place DELTA decoding, and postponed signaling `dref`
    readiness until block 0 completes its entire backward pipeline.
* Added a new example demonstrating sparse coordinates storage and retrieval
  (`examples/sparse_coords.c`).

Changes from 3.3.5 to 3.4.0
===========================

This is a minor release introducing an opt-in Blosc1-compatible chunk writer,
bounded-memory APIs for variable-length block decompression, as well as
important bug fixes and robustness improvements in DELTA filter decoding, blocksize
tuning, ZFP codec handling, b2nd slicing, and thread management.

* **New opt-in writer for Blosc1 (C-Blosc 1.x compatible) chunks**:
  `blosc2_ctx_set_blosc1_format()` makes a compression context write chunks in
  format version 2 with the 16-byte header, which C-Blosc 1.x can decode (stock
  C-Blosc2 chunks, even with `BLOSC_BLOSC1_COMPAT`, cannot be). Besides the
  header, such chunks follow the version 2 bitshuffle rule (a block is
  bit-shuffled only if its number of elements is a multiple of 8) and only split
  blocks that a C-Blosc 1.x reader also splits. Only plain shuffle/bitshuffle with
  the blosclz, lz4, lz4hc, zlib and zstd codecs are supported; anything else
  (other filters including delta, other codecs, dictionaries, variable-length
  blocks) fails with an error. Off by default, no ABI change. The
  `BLOSC_BLOSC1_COMPAT` environment variable now enables the same mode for
  `blosc1_compress()` (it previously only dropped the extended header, still
  writing a format version 5 chunk), so delta there is now an error.
  `blosc2_ctx_get_blosc1_format()` reports whether a context is in this mode. The
  filter may be in any slot of the pipeline; a prefilter is applied as usual.
  Thanks to Mark Kittisopikul (@mkitti).
* Added `blosc2_vlblock_get_nbytes_ctx()` to query one block's uncompressed size
  without payload, dictionary, or scratch allocation. Lazy queries read only
  the selected four-byte prefix.
* Added `blosc2_vldecompress_block_into_ctx()` for single-block decompression
  into a caller-owned buffer. Capacity is checked before dictionary/scratch
  allocation, and scratch is sized from the admitted block. Both APIs support
  ordinary and lazy VL chunks. The existing allocating API is unchanged.
* **Fixed DELTA filter decoding on partial chunks, maskout, and getitem**:
  When an array compressed with the DELTA filter was sliced or read partially,
  non-zero blocks could be corrupted because DELTA encodes blocks > 0 relative
  to block 0. If block 0 was masked out or omitted (such as in `b2nd`'s compact
  read path for small block fractions, or in block-level getitem), subsequent
  blocks decoded against uninitialized memory. b2nd now disables the compact
  path for DELTA and always unmasks block 0, and `_blosc_getitem` and
  `blosc2_decompress_block_ctx` fall back to full chunk decompression when DELTA
  is active. Destination pointers and sizes are reset after fallback decompression
  to avoid leaving dangling references on reused contexts. Fixes Blosc/python-blosc2#740.
  Thanks to Karol Gotkowski (@Karol-G) for reporting this issue.
* **Fixed bit-shuffled Blosc1 chunks with leftover bytes being decoded incorrectly**:
  When reading a chunk with format version 2 whose bit-shuffled blocks have a
  number of elements that is a multiple of 8, the bytes left over after the last
  whole element were not copied to the output, so the end of the buffer was
  garbage while the call reported success. They are now copied, as C-Blosc 1.x
  does. See #812. Thanks to Mark Kittisopikul (@mkitti).
* **Fixed chunks that could not be read back when the requested block size was not a
  multiple of the typesize**: the tuner rounds a requested block size down to a multiple
  of the typesize, but the chunk header recorded the size that had been asked for, so a
  reader cut the chunk into blocks of a different size and failed (error -3, or wrong
  data) with every filter and codec. The header now records the block size that is used.
  Thanks to Mark Kittisopikul (@mkitti).
* **Fixed the block size of buffers with a typesize above `BLOSC_MAX_TYPESIZE`**: such
  buffers are stored as a stream of bytes with a typesize of 1, but the tuner chose the
  block size with the large typesize and only then was it capped. A buffer shorter than
  the typesize was split into blocks of one byte (200 bytes of typesize 300 took 1831
  bytes) and a longer one got a block size that was a multiple of the large typesize.
  The typesize is now capped before the tuner runs, so that it is blocked exactly like a
  typesize of 1. Thanks to Mark Kittisopikul (@mkitti).
* `blosc2_compress_ctx()` with a typesize of 0 stopped with SIGFPE (a division by
  zero when choosing the block size). It now returns `BLOSC2_ERROR_INVALID_PARAM`.
  Thanks to Mark Kittisopikul (@mkitti).
* **Hardened ZFP codec against bitstream over-read and invalid metadata**:
  ZFP bitstream decompression now operates from a zero-padded buffer sized to
  `zfp_stream_maximum_size()`, preventing out-of-bounds heap reads when 64-bit
  word reads extend past unaligned payloads (`blocks * bits` not a multiple of 64).
  Also guarded against word-alignment over-read in `zfp_getcell()`, removed
  redundant stream opens, validated metalayer bounds via `b2nd_deserialize_meta_inline`,
  and rejected non-positive blockshapes and invalid `ndim`.
  Thanks to @kalt2212 and Farkhalit Rida (@fr-manvi).
* **Hardened `b2nd_get_slice_nchunks` bounds handling and allocation**:
  Clamped slice bounds against negative values and `extshape`, sized `chunks_idx`
  from slice bounding boxes to prevent mismatch overflows, protected against
  multiplication overflow on 32-bit platforms, and handled empty slices and
  shrinking reallocations without memory leaks.
  Thanks to Farkhalit Rida (@fr-manvi).
* **Rejected split blocks where streams do not cover blocksize**:
  In `blosc_d`, decompression verifies that `neblock * nstreams == bsize` and returns
  `BLOSC2_ERROR_DATA` if split streams fail to cover the full block, avoiding leaving
  bytes unwritten in destination buffers (backported from C-Blosc #407).
  Thanks to @suraiya-ctrl.
* **Avoided unused parallel work for small block counts**:
  Single-block compression and decompression jobs remain serial when `nthreads > 1`,
  avoiding worker thread pool startup and overhead when threads cannot be used.
  Parallel dispatch also caps worker entries to `min(nthreads, nblocks)`.
  Fixed thread backend initialization on Windows. Thanks to
  Johnny Kao (@johnny-kao).
* Added `examples/vlchunks.c` illustrating variable-length chunk usage, updates,
  compression, and verification. Thanks to Lance Uymatiao (@lanceu0128).

Changes from 3.3.4 to 3.3.5
===========================

This is a bugfix and maintenance release addressing several robustness and
security issues reported via OSS-Fuzz in BloscLZ, ZFP codec plugins, and frame
handling.

* **Fixed integer overflow in BloscLZ match-length accumulation (heap-buffer-overflow)**:
  In `blosclz_decompress`, the `MATCH_LONG` decoding loop (`ctrl >> 5 == 7`)
  accumulated continuation bytes (`0xFF`) into a signed 32-bit integer (`len`)
  without overflow protection. After ~8 MB of `0xFF` bytes, `len` could wrap
  past `INT32_MAX` into negative values, bypassing the `len > maxout` check and
  causing a severe out-of-bounds heap write in `copy_match`. This is resolved
  by checking `len > maxout - code` before the addition, rejecting invalid matches
  before any overflow can occur. Reported via OSS-Fuzz (`decompress_chunk_fuzzer`).

* **Fixed heap-buffer-overflow in ZFP decompression paths**:
  In `zfp_acc_decompress`, `zfp_prec_decompress`, and `zfp_rate_decompress`,
  a ZFP bitstream was opened on the compressed input without checking whether the
  buffer was sufficiently sized for the stream reads dictated by codec parameters
  and field dimensions. A crafted frame with a large `compcode_meta` and a small
  payload could trigger an out-of-bounds read in ZFP's `stream_read_word`. Added
  validation of the required bitstream size before decompression to ensure the
  input buffer is large enough, returning `BLOSC2_ERROR_FAILURE` otherwise.
  Reported via OSS-Fuzz (`decompress_frame_fuzzer`).

* **Fixed division by zero (FPE) in `frame_get_chunk` and `frame_get_lazychunk`**:
  When processing special-value chunks, a crafted frame with `chunksize <= 0`
  caused a floating-point exception (division by zero) in the `nbytes % chunksize`
  calculation for the last chunk. Added validation to ensure `chunksize > 0` before
  evaluating the modulo expression, returning `BLOSC2_ERROR_INVALID_HEADER` on
  invalid chunk sizes. Reported via OSS-Fuzz (`decompress_frame_fuzzer`).

There are no API or format changes in this release.

Changes from 3.3.3 to 3.3.4
===========================

This release introduces bounded-memory tail compaction for contiguous on-disk
frames and clean file eviction for payload-free chunks in sparse frames.

* **Bounded-buffer tail compaction in contiguous frames**:
  When updating a chunk in place within an on-disk contiguous frame (`cframe`),
  a change in compressed size requires shifting all subsequent chunks in the
  payload tail.  Previously, Blosc2 allocated a single heap buffer sized to the
  entire remaining tail (`malloc(tail_nbytes)`).  For multi-gigabyte or terabyte
  frames, updating an early chunk could require gigabytes of RAM, risking
  out-of-memory aborts.

  Tail compaction now uses an internal bounded-buffer movement helper
  (`frame_move_range`) capped at 1 MiB (`FRAME_TAIL_COPY_BUFFER_CAP`), decoupling
  RAM consumption from frame size:
  - Shifts forward when shrinking (`dst < src`) and backward when expanding
    (`dst > src`) to guarantee overlap safety across any displacement.
  - Reads each segment fully into owned scratch memory before writing, avoiding
    pointer invalidation when memory-mapped files are remapped during expansion.
  - Adds checked arithmetic to prevent integer overflow and negative buffer
    allocations.
  - Consolidates error cleanup paths in `frame_update_chunk()` and
    `frame_update_trailer()`, and accounts for `frame->file_offset` on truncation.

* **Sparse frame special chunk file removal**:
  Updating a chunk to a payload-free special value (such as ZERO, UNINIT, or NAN)
  in a sparse frame (`sframe`) previously truncated the chunk file to 0 bytes
  rather than deleting it.  Repeated cache eviction and refill cycles could leave
  thousands of empty chunk files (`0000000X.chunk`), cluttering directories and
  exhausting filesystem inodes.

  Updating to a payload-free special value now unlinks and deletes the old
  physical chunk file (`sframe_delete_chunk()`), matching the representation of
  never-materialized special chunks:
  - `BLOSC2_SPECIAL_VALUE` chunks (which store repeated payload data) retain
    their physical chunk file.
  - Adopts recoverable-orphan ordering: the chunk file is deleted only after
    publishing the updated offsets index and trailer to disk.
  - Properly tracks the preceding physical chunk ID when logical chunks have been
    reordered.
  - Custom I/O backends that map file paths are handled cleanly: standard backends
    use `remove()` (treating `ENOENT` as idempotent success), while custom backends
    use their registered callbacks (`open`, `truncate` to 0, `close`), preventing
    unintended file operations on host paths.
  - Eviction failures occurring after the metadata update has been committed are
    logged as warnings rather than returning an error, preventing committed
    updates from being reported as failures.

* **Memory mapping (`mmap`) fixes and external file growth preservation**:
  - Memory remapping on non-Linux POSIX systems (macOS, BSD) in
    `blosc2_stdio_mmap_write()` now maps cleanly to a new address before
    unmapping the old one, avoiding `MAP_FIXED` pitfalls.
  - In `blosc2_stdio_mmap_destroy()`, file size truncation respects external
    growth.  On Windows, file padding to `mapping_size` is only trimmed if the
    file has not grown externally, avoiding truncating appends made by other
    handles.  On POSIX, avoids truncating away external writes or appends.

* **New benchmarks and tests**:
  - Added `bench/bench_compact_tail.c` to benchmark tail updates across
    different buffer caps and chunk positions (with portable timing support
    across POSIX and Windows).
  - Added comprehensive test suites in `tests/test_compact_tail_update.c` and
    `tests/test_sframe_special_eviction.c`.

There are no API or format changes in this release.

Changes from 3.3.2 to 3.3.3
===========================

This is a bugfix and security release fixing bounds checking issues in BloscLZ.

* **Fixed integer and pointer overflow in BloscLZ decompression bounds checks.**
  In `blosclz_decompress`, match length accumulation in the length-extension
  loop (`while (code == 255)`) was unbounded, allowing crafted chunks to grow
  `len` arbitrarily large.

  On 32-bit platforms (and WebAssembly `wasm32`), pointer arithmetic `op + len`
  wrapped modulo 2^32 when destination buffers were allocated high in the
  virtual address space, bypassing the `op + len > op_limit` guard and leading
  to out-of-bounds heap writes. On 64-bit platforms, an excessively large input
  could similarly trigger signed `int32_t` overflow.

  This has been resolved by:
  - Capping match length accumulation inside the extension loop early with
    `if (len > maxout) return 0;`.
  - Converting all pointer-addition bounds checks (`op + len > op_limit`, literal
    copy checks, and compressor macros) into safe subtraction form
    (`len > op_limit - op`).
  - Adding a regression test in `tests/test_blosclz_bounds.c`.

  Thanks to Lylan from QI-ANXIN Technology Research Institute for discovering
  and responsibly reporting this vulnerability.

There are no API or format changes in this release.


Changes from 3.3.1 to 3.3.2
===========================

This is a bugfix release, mainly about BYTEDELTA.

The BYTEDELTA filter silently corrupted the tail of any block whose length is
not a multiple of the typesize.  It splits a block into `typesize` byte streams
of `length / typesize` bytes each, and the last `length % typesize` bytes fell
outside every stream, so they were never written to the output -- in both the
forward and the backward pass, leaving whatever the destination buffer happened
to hold.  Those trailing bytes are now passed through verbatim in both
directions, which is what SHUFFLE already does with the same remainder (and why
SHUFFLE alone roundtrips fine while any pipeline containing BYTEDELTA did not).

Blocks whose length is a multiple of the typesize are unaffected, so existing
data still decodes bit for bit.  Data written by the old encoder at a
non-multiple length cannot be recovered: those tail bytes were never encoded in
the first place.

Also, the installed CMake package now exports the configured
`CMAKE_INSTALL_INCLUDEDIR` instead of a hardcoded `include`, so consumers of
installs that use a different include directory get the right path.

There are no API or format changes in this release.


Changes from 3.3.0 to 3.3.1
===========================

This release is about making reads from on-disk frames faster.

Reads from on-disk frames got noticeably faster.  The default filesystem I/O
backend now uses positioned reads and writes (`pread`/`pwrite`, `ReadFile`/
`WriteFile` with an explicit offset on Windows) instead of seek + stdio, and a
frame keeps a single read handle open instead of opening and closing the file
several times per chunk fetch.  Scattered small reads out of a cframe are about
3x faster in our microbenchmarks; the gain grows with how many small reads a
workload does.  User-registered I/O backends are unaffected: they keep their
one-handle-per-reader contract.

Concurrent readers gain the most, since the per-access open/close this removes
was paid by every process and contended in the kernel.  Eight processes each
doing 300 random slice reads over the same 269 MB frame went from 0.52 s to
0.36 s of wall time, and from 3.85 s to 2.58 s of CPU (Apple M4 Pro): about
1.4x, against 13% for a single reader.  The advantage of opening such files with
`mmap_mode="r"` narrows accordingly -- not because memory mapping got slower,
but because the regular path caught up.

Note that an open on-disk schunk now holds one file descriptor for as long as it
stays open, where before descriptors were only taken for the duration of each
read.  To keep that from exhausting the process's descriptor budget, the number
of cached handles is capped at min(96, RLIMIT_NOFILE/16) -- schunks past the cap
fall back to the previous open-per-read behaviour.  Set the
**BLOSC_MAX_CACHED_READERS** environment variable to choose a different cap, or
to 0 to switch the cache off entirely.  Handle caching is currently POSIX-only:
on Windows the C runtime opens files without FILE_SHARE_DELETE, so a cached
handle would make unlinking or renaming an open frame file fail.

As a side effect of dropping `fseek()`, reads and writes past 2 GB no longer
fail on 32-bit builds whose `off_t` is 64-bit wide.

There are no API or format changes in this release.


Changes from 3.2.3 to 3.3.0
===========================

This release hardens the paths that read data described by untrusted metadata,
and adds a small API for reading a byte range out of a chunk.

Crafted `.b2nd` files could overflow the b2nd shape arithmetic and reach a
division by zero or an undersized allocation, and crafted chunks without an
extended header could be read past their end.  Both are fixed.  Users opening
b2nd files or chunks they did not produce themselves should upgrade.

Separately, `blosc2_getitem_ctx()` turned out to be easy to misuse for typesizes
above `BLOSC_MAX_TYPESIZE`, where its unit silently becomes the byte rather than
the element; `blosc2_getitem_bytes_ctx()` is the unambiguous counterpart, and
two schunk read paths that got this wrong are fixed.

This is a minor release: `blosc2_getitem_bytes_ctx()` is new, but nothing was
removed or changed incompatibly, so the SOVERSION is unchanged and existing
binaries keep working.

Security fixes
--------------

* **Fixed integer overflows in b2nd shape handling reachable from a crafted
  ``.b2nd`` file** (#795).  ``update_shape_struct()`` accumulated the shape,
  chunkshape and blockshape products into ``int32_t`` (``chunknitems``,
  ``blocknitems``) and ``int64_t`` (``nitems``, ``extnitems``,
  ``extchunknitems``) fields without any overflow check.  Signed overflow is
  undefined behaviour, and a wrapped product reached both divisors and
  allocation sizes: a metalayer declaring ``blockshape={65536, 65536}`` was
  accepted by ``b2nd_open()`` with ``blocknitems == 0``, and the first data
  access then divided by zero (SIGFPE on x86-64; on aarch64 the division
  silently yields 0 instead).  Products that wrapped to a small positive value
  could instead drive out-of-bounds offsets.

  All the products are now computed with checked multiplications and rejected
  with ``BLOSC2_ERROR_INVALID_PARAM``.  The same guard covers the creation path,
  which shared the overflow, plus a third site in ``b2nd_create_ctx()`` that
  wrapped ``cparams->blocksize``.

* **Fixed int64 to int32 truncation of chunk buffer sizes** (#795).
  ``b2nd_get_slice_cbuffer()``/``b2nd_set_slice_cbuffer()`` and
  ``orthogonal_selection()`` sized a chunk buffer with a truncating cast of
  ``extchunknitems * typesize`` while the copy offsets kept using the full
  extent, so a shape whose product fits in ``int32_t`` but whose byte count does
  not produced a heap buffer overflow.  Both sites now compute in 64 bits and
  refuse anything above ``INT32_MAX``.

  Reported by Akhil Koul.

* **Fixed an out-of-bounds read of the flags2 byte in the schunk append, insert
  and update paths** (#792).  That byte lives at offset 0x1e, inside the
  extended header, but a Blosc1-style chunk is only
  ``BLOSC_MIN_HEADER_LENGTH`` (16) bytes long and carries no flags2 at all, so
  handing such a chunk to ``blosc2_schunk_append_chunk()`` read 15 bytes past
  the end of the caller's buffer.  All the sites now go through one helper that
  looks the size up first.

  The helper also decides whether a chunk has a flags2 byte from the flags, the
  way ``read_chunk_header()`` does, rather than from the chunk size: a
  Blosc1-style chunk with 16 or more bytes of payload is long enough to reach
  offset 0x1e, where it holds compressed data.  Reading that as flags2 could
  mark a schunk as using variable-length blocks out of thin air, and the flag
  is persisted into the frame.

  Reported and largely fixed by Farkhalit Rida.

New features
------------

* **New ``blosc2_getitem_bytes_ctx()``**, a byte-counting counterpart to
  ``blosc2_getitem_ctx()``.  The unit of the latter is the typesize the
  *chunk* records, which is 1 for typesizes above ``BLOSC_MAX_TYPESIZE``
  (255), so its meaning silently changes with the typesize; bytes do not.
  Prefer it in generic code that does not choose the typesize itself, and
  ``blosc2_getitem_ctx()`` where the typesize is known and at most 255, as
  counting in items reads better there.  ``start`` and ``nbytes`` must be
  multiples of the typesize stored in the chunk, which is vacuous above the
  cap and automatic for callers deriving offsets from the real typesize.

  ``blosc2_getitem_ctx()`` is unchanged and is not deprecated; its docs now
  spell out the unit and point at the new entry point.  The three in-tree
  call sites (``blosc2_schunk_get_slice_buffer()``,
  ``blosc2_schunk_get_sparse_buffer()`` and the b2nd compact get path) now
  use it, so the typesize-cap rule lives in exactly one place again.

Bug fixes
---------

* **Fixed wrong results in schunk slice and sparse reads for typesize > 255.**
  ``blosc2_schunk_get_slice_buffer()`` derived its ``blosc2_getitem_ctx()``
  item counts by dividing byte offsets by ``schunk->typesize``, but chunks
  whose typesize exceeds ``BLOSC_MAX_TYPESIZE`` (255) are compressed with an
  internal typesize of 1, so getitem counts bytes for them.  Slices that did
  not cover a chunk exactly mostly failed with ``BLOSC2_ERROR_FAILURE``, and
  single-element slices returned the wrong bytes with a success return code.
  The single-coordinate path of ``blosc2_schunk_get_sparse_buffer()`` had the
  same confusion.  Both now convert through the chunk's actual item unit.
  See #796.

* ``blosc2_getitem_ctx()`` now returns ``BLOSC2_ERROR_DATA`` instead of a
  short byte count when it cannot decode every requested item, so a partial
  decode no longer looks like a success to callers that only test for a
  negative return.

* Fixed a memory leak and a dangling non-NULL output pointer in
  ``array_without_schunk()`` when the shape could not be validated, and a leak
  of the deserialized dtype in ``b2nd_from_schunk()`` on the same path.  These
  were only reachable once the shape checks above made that path possible.

* Fixed the build on FreeBSD and the other BSDs (#794).  ``-D_XOPEN_SOURCE=600``
  leaves ``__BSD_VISIBLE`` undefined there, which hides ``flock()`` and the
  ``LOCK_*`` constants behind the guard in ``<sys/fcntl.h>``, so ``frame.c``
  failed to compile.  It now drops ``_XOPEN_SOURCE`` for that one file; it
  cannot be dropped build-wide, because ``my_malloc()`` keys its
  ``posix_memalign()`` path off it.  Reported by Erik Schnetter.


Changes from 3.2.2 to 3.2.3
===========================

Bug fixes
---------

* **Fixed data corruption in b2nd get_slice for typesize > 255.**  The
  compact get path introduced in 3.2.2 passed item counts to
  ``blosc2_getitem_ctx()`` in array-typesize units, but chunks whose
  typesize exceeds ``BLOSC_MAX_TYPESIZE`` (255) are compressed with an
  internal typesize of 1, so small slice reads returned truncated blocks
  (only the first ``blocknitems`` bytes were correct).  Item counts are
  now expressed in the chunk's actual item unit, keeping the fast path
  both correct and O(request) for large typesizes.  Added a regression
  test covering typesize > 255 on the get_slice path.

Notes
-----

* This is a hot-fix release with no API/ABI changes.  Users of 3.2.2
  reading slices from b2nd arrays with typesize > 255 should upgrade.


Changes from 3.2.1 to 3.2.2
===========================

Performance improvements
------------------------

* **Avoid chunk-sized scratch allocation for small b2nd get_slice
  requests.**  ``get_set_slice()`` in the b2nd path previously malloc'd a
  full extended-chunk-sized scratch buffer on every call, even when the
  block maskout meant only one block was decompressed into it.  For large
  chunks the mmap/munmap page-table work alone is O(chunksize), so reading
  a single 1.6 MB block from a 128 MB chunk could cost up to 3x more than
  the same read from a small chunk.  Now the get path counts the needed
  blocks after building the maskout, and when they are a small part of the
  chunk, decompresses just those blocks one at a time via
  ``blosc2_getitem_ctx()`` into a reusable block-sized buffer — small
  reads stay O(request) instead of O(chunksize), and on-disk frames only
  read the touched blocks.  Larger requests keep the existing parallel
  block-decompression path unchanged, and the chunk-sized scratch is now
  allocated lazily only when that path (or a set operation) actually runs.
  Single-block reads from large chunks are now flat ~0.33 ms regardless
  of chunk size.

Documentation
-------------

* Broad refresh: annotated every ROADMAP-TO-3.0 item as Done/Ongoing/
  Deferred now that 3.0 is out, and added a new ROADMAP-TO-4.0 with the
  deferred items as current goals.  Fixed several stale references
  (python-blosc2 status, NEON bitshuffle, citation year, Twitter→Mastodon,
  master→main, header paths), and assorted grammar/markup fixes.

Notes
-----

* This is a maintenance release with no API/ABI changes.

Changes from 3.2.0 to 3.2.1
===========================

* New `blosc2_schunk_refresh()` API: an explicit, data-free re-sync point
  for a plain `blosc2_schunk` reader handle in a Growth-SWMR setup, mirroring
  `b2nd_refresh()` for b2nd arrays. Useful for polling for another handle's
  changes without touching data.

Changes from 3.1.5 to 3.2.0
===========================

New features
------------

* **Opt-in cross-process locking** for disk-based frames, via a sidecar
  lock file (``.b2lock``, ``flock``/``LockFileEx``) plus a generation
  counter that detects mutations other handles made even when the on-disk
  length is unchanged.  Enable it per-handle (``blosc2_stdio_params.locking``,
  or the equivalent for other I/O backends) or fleet-wide with the
  ``BLOSC_LOCKING`` environment variable.  Advisory: every handle touching
  the container must opt in.  Not supported over NFS.
* **`blosc2_schunk_lock()` / `blosc2_schunk_unlock()`**: a bracket API to
  hold the exclusive frame lock across several operations, making a
  multi-step mutation atomic to other locked handles instead of only each
  individual call.  No-ops on a handle without locking enabled.
  `b2nd_resize()` and `b2nd_set_slice_cbuffer()` now bracket their own
  multi-chunk sequences this way too, so a locked reader never observes a
  half-applied resize or slice write, and two overlapping slice writers no
  longer interleave at chunk granularity.
* **Growth-SWMR** (single writer, multiple readers): a reader handle
  opened on a disk-based frame or b2nd array now follows shape/length
  growth made through another handle (typically another process) on its
  next access, without reopening.  New public `b2nd_refresh()` reader-side
  API, and `examples/b2nd/example_growth_swmr.c` demonstrating the
  contract.  Works with or without locking; only the on-disk length is
  polled without it, so growth is virtually always noticed but a
  same-length mutation may not be until the next one that changes it.
* **Stale-handle coherence fixes**: a handle whose cached view of an
  on-disk frame goes stale (another handle rewrote it) now re-syncs before
  trusting cached state, closing gaps in `blosc2_vlmeta_exists()` and in
  the counters (`nbytes`/`cbytes`/`nchunks`) that
  `blosc2_schunk_append_chunk()`/`blosc2_schunk_insert_chunk()` apply their
  deltas to.  Also fixed:

  - A race between opening a frame and a concurrent writer growing or
    otherwise mutating it (`blosc2_schunk_open_offset_udio()` could
    return ``NULL`` on a transient "frame length exceeds file boundary"
    read instead of retrying it).
  - A torn read during the (unlocked) staleness poll used to hard-error
    instead of keeping the cached view and retrying on the next poll, as
    intended.
  - A leak, and a free of an uninitialized pointer in
    `blosc2_schunk_copy()`, on an unreadable-frame staleness poll (hit
    legitimately by a freshly created, not-yet-flushed file-backed
    schunk).

API/ABI notes
-------------

* Appends `change_tick` to `blosc2_schunk` struct and `last_tick` to
  `b2nd_array_t`, and adds `locking` to `blosc2_stdio_params` and the new
  `BLOSC2_ERROR_LOCK` error code.  No existing field or function signature
  was altered, but this alters the ABI as two public structs have an
  additional field; the shared library's `SOVERSION` is bumped accordingly
  (8 to 9).

Notes
-----

* Advisory locking is not a replacement for a real lock manager: it only
  protects a container if every handle on it (across every process)
  enables it.  It does not work on network filesystems (NFS), and is
  incompatible with memory-mapped I/O.
* See ``plans/high-level-formats-locking.md`` and
  ``plans/todo-locking-swmr.md`` in the source tree for the full design
  rationale and known follow-ups.

Changes from 3.1.4 to 3.1.5
===========================

Fixes
-----

* Fix decompression of **all-zeros buffers** whose length is not a multiple
  of ``typesize``.  ``read_chunk_header()`` previously rejected
  ``BLOSC2_SPECIAL_ZERO`` chunks whose ``nbytes`` was not a multiple of
  ``typesize``.  However, all-zeros decompression is just a ``memset`` and
  works regardless of element alignment, so the check was overly strict for
  this case (it remains valid for ``SPECIAL_NAN``, ``SPECIAL_VALUE``, and
  ``UNINIT``, whose callers do enforce alignment).  This affected, for
  example, python-blosc2's ``compress2`` → ``decompress2`` round-trip for
  all-zeros payloads such as ``bytes(707658)`` with ``typesize=8``
  (``707658 % 8 == 2``).  A regression test with 9 parametrized cases has
  been added.  Closes Blosc/python-blosc2#665.

Notes
-----

* This is a maintenance release with no API/ABI changes.

Changes from 3.1.3 to 3.1.4
===========================

Security hardening
------------------

This release extends the block-geometry validation introduced in 3.1.3 to
two more multidimensional plugin filters: **ndcell** and **ndmean**.

* **ndcell**: ``ndcell_forward()`` and ``ndcell_backward()`` now validate
the ``b2nd`` metalayer geometry in 64-bit arithmetic, rejecting non-positive
block dimensions and blockshapes whose product exceeds the buffer size.
This prevents a heap buffer overflow in the decompression path that could
be triggered by a crafted blockshape whose 32-bit product wraps back onto
``length``, passing the old validity check while the scatter-write index
arithmetic used the true (huge) dimensions.

* **ndmean**: Same class of fix applied to ``ndmean_forward()`` and
``ndmean_backward()``.  Both now use 64-bit block-size computation with
overflow-rejection and non-positive dimension checks at the earliest
possible point.

Both fixes ship with dedicated regression tests that explicitly craft the
overflowing/wrapping geometries to prevent silent regressions.

Thanks to @metsw24-max and @saddamr3e for all these improvements.

Build / portability
-------------------

* Recognize **riscv64** (and riscv32) targets in CMake.  RISC-V builds now
correctly disable SSE/AVX/NEON/ALTIVEC acceleration and fall back to the
generic shuffle path, avoiding miscompilation or silent build failures on
this emerging architecture.  Thanks to @carlosqwqqwq.

Fixes
-----

* Fix a **memory leak** in ``create_shared_pool()`` when thread creation
fails partway through building a shared thread pool.  Previously, a failed
``pthread_create`` leaked the pool struct, thread and context arrays,
synchronization primitives, and all per-thread scratch buffers initialized
so far.  This was most visible under Emscripten/WASM (e.g., Pyodide),
where every compress/decompress with ``nthreads > 1`` leaked the
partially-built pool.  The fix adds a single error-unwind path that
properly signals shutdown to already-started workers, joins them, tears
down orphaned contexts, and releases all resources.

* Fix a potential **NULL thread-pool SEGV** when shared-pool creation fails
in ``do_job()``.  ``do_job()`` previously ignored ``check_nthreads()``'s
return code, so a failed parallel backend (``context->thread_pool == NULL``)
would still reach ``parallel_blosc()`` and crash on multi-block data.
It now falls back to the serial path when ``rc < 0``.  The fallback is
self-healing: the next ``do_job()`` call re-attempts the attach.

Notes
-----

* This is a maintenance release with no API/ABI changes.

Changes from 3.1.2 to 3.1.3
===========================

Security hardening
------------------

* Harden ndlz, zfp, and ndmean plugin codecs/filters against malformed or
  attacker-crafted ``b2nd`` metalayers.  The block geometry for these
  multidimensional plugins is read from the ``b2nd`` metalayer, which is
  under user/remote control.  Without validation, a crafted metalayer could
  trigger heap buffer overflows or out-of-bounds writes during decompression.

* **zfp**: Added ``zfp_check_output_size()`` that validates the b2nd
  metadata return value, ndim range, typesize, and performs an
  overflow-safe computation of ``prod(blockshape) * typesize`` against the
  output buffer size.  Non-positive block dimensions are rejected.
  Compressors now also check deserialize returns and free buffers on every
  early-return path.  A regression test covering oversized, zero-dimension,
  and int64-overflow blockshapes has been added.

* **ndlz**: Both ``ndlz4x4`` and ``ndlz8x8`` decoders now validate the
  ``b2nd_deserialize_meta`` return value and properly free
  shape/chunkshape/blockshape buffers (and ``bufarea``) on early-return
  paths.

* **ndmean**: Validates the deserialize return and ndim range, and sizes
  the shape/chunkshape/blockshape buffers for ``B2ND_MAX_DIM``.

* Validate NDLZ decompression input references, preventing potential issues
  with untrusted or malformed inputs reaching the ndlz4x4 and ndlz8x8
  decompressors.

Thanks to @metsw24-max for all these improvements.

Performance improvements
------------------------

* Use a lazy chunk instead of eagerly reading the whole chunk in the frame
  code path.  This avoids unnecessary I/O and decompression when only part
  of a chunk is needed.

Fixes
-----

* Better handling of the ZFP codec workflow when ``input_len`` is smaller than
  the block size in the zfp plugin.

Notes
-----

* This is a maintenance release with no API/ABI changes.

Changes from 3.1.1 to 3.1.2
===========================

Hotfixes
--------

* Fix a regression in ``b2nd_get_orthogonal_selection()`` and
  ``b2nd_set_orthogonal_selection()`` introduced by the 3.1.1 batching
  optimization.

* Add a regression test covering orthogonal get/set selections across outer
  dimensions.

Notes
-----

* This is a hot-fix release with no API/ABI changes.

Changes from 3.1.0 to 3.1.1
===========================

Performance improvements
------------------------

* Optimize ``b2nd_get_orthogonal_selection()`` for axis-based row/column
  selections by reusing the chunk decompression buffer across visited chunks
  and batching consecutive innermost-dimension element copies.

  In internal benchmarks, this makes orthogonal selections up to about
  2.6x faster (for example, on the ``blosc2.take()`` ndim=2 benchmark with
  100M elements, 6388 indices, and ``axis=0``).

Documentation improvements
--------------------------

* Include static-inline functions in the user-facing API docs, so header-only
  entry points such as ``b2nd_deserialize_meta_inline()`` show up correctly in
  the generated reference manual.

* Add the public functions that were missing from the reference docs,
  including recently added sparse getters, VL-block/context helpers,
  defaults accessors, and utility functions.

* Add ``doc/check_missing_docs.py`` to help ensure that public APIs are not
  accidentally left undocumented in future releases.

Notes
-----

* This is a maintenance release with no API/ABI changes.

Changes from 3.0.3 to 3.1.0
===========================

New features
------------

* New sparse coords getter API for extracting arbitrary sets of
  coordinates in a single call, much faster than repeated individual
  `getitem` operations:

  - ``blosc2_schunk_get_sparse_buffer()`` extracts a set of flat
    (1-dimensional) coordinates from a schunk into a caller-provided
    buffer.  It batches coordinates by chunk internally to minimize
    decompression overhead.

  - ``b2nd_get_sparse_cbuffer()`` does the same for multidimensional
    (b2nd) arrays, accepting an array of *n*-dimensional coordinates and
    returning the corresponding values into a C buffer.

  Both APIs support regular and special-value (zero/NaN/run-length)
  schunks, as well as frame-backed and callback-threaded schunks.

* ``b2nd_deserialize_meta_inline()`` — a new static-inline version of
  ``b2nd_deserialize_meta()`` available from the header ``b2nd.h`` without
  linking against ``libblosc2``.  Together with the already-inline
  ``blosc2_meta_get()``, this lets external codec/filter plugins (like
  ``blosc2_grok``) use the b2nd metadata API without pulling all of
  ``libblosc2``'s internal symbols (ZFP, Zstd, …) into the global
  namespace, which could otherwise shadow symbols from other libraries
  that need differently-configured builds of the same dependencies.
  The existing ``b2nd_deserialize_meta()`` ABI entry point is preserved
  as a thin wrapper for backward compatibility.

* Globally registered codec IDs **J2K** (124) and **HTJ2K** (125) for
  upcoming JPEG 2000 / High-Throughput JPEG 2000 plugins.
  Thanks to @alemirone.

Fixes
-----

* Fix ``swap_store()`` for big-endian machines.
* Fix divide-by-zero in ``b2nd_update_shape``.  Thanks to @metsw24-max.
* Fix trailer vlmetalayer-parsing and a NULL-check on a missing allocation.
* Rename ``blosc2_schunk_get_sparse`` → ``blosc2_schunk_get_sparse_buffer``
  in the test file and error messages for consistency with the public header.
  Thanks to @metsw24-max.

Changes from 3.0.2 to 3.0.3
===========================

* Harden frame parsing against malformed trailer lengths, invalid metalayer
  offsets and lengths, and lazy-chunk compressed sizes that extend past the
  end of a frame.  This prevents invalid offset computation,
  out-of-bounds reads, and a double-free on malformed inputs.  Thanks to
  @metsw24-max.

* Fix integer-overflow paths in b2nd chunk-size and slice-buffer
  calculations that could otherwise lead to heap corruption or invalid
  allocations.  Thanks to @metsw24-max.

* Improve stdio and mmap I/O safety by validating NULL streams, file sizes,
  offsets, and integer conversions, and by tightening cleanup/error paths.
  Thanks to @metsw24-max.

* Replace unsafe string formatting/concatenation in compressor listing,
  codec-version reporting, directory helpers, and frame path handling with
  bounded operations and allocation checks.  Thanks to @metsw24-max.

* Validate negative indices in offset reordering to reject malformed offset
  tables more reliably.  Thanks to @uwezkhan.

* Add regression tests covering malformed frame trailer/metalayer data,
  lazy-chunk bounds, b2nd chunk-size overflows, stdio validation, mmap error
  handling, and negative reorder offsets.

Changes from 3.0.1 to 3.0.2
===========================

* Fix for windows when using ctx API from multiple threads.  Closes #763.
  Thanks to Christoph Gohlke (@cgohlke).

* Harden metalayer APIs against invalid lengths and unsafe memory usage.
  PR #758.  Thanks to @metsw24-max.

* Fix DELTA pipelines after byte-transforming filters (e.g. shuffle).

Changes from 3.0.0 to 3.0.1
===========================

* Add BLOSC_DEPENDENCY_MODE to choose BUNDLED, EXTERNAL, or AUTO
  dependency resolution, defaulting to BUNDLED for compatibility.

* Add BLOSC_ENABLE_ZFP to make ZFP optional in external builds while
  still allowing users to require or disable it explicitly.

* Add external ZFP discovery and improve LZ4/Zstd find modules so
  external builds provide proper imported targets and include dirs.

* Avoid dependency CMake variables polluting the Blosc2 package install
  dir, and install Blosc2 config files under the expected Blosc2 path.

* Document the new options for distro packagers.

Changes from 3.0.0-rc2 to 3.0.0
===============================

* Fixes an integer overflow in VL-block decompression where cumulative
  blocknbytes was tracked in a 32-bit integer. PR #753. Thanks to @metsw24-max.

* Fix data races in global configuration APIs using mutex protection. PR #753.
  Thanks to @metsw24-max.

* Different typos fixed.  Thanks to @DimitriPapadopoulos.

Changes from 3.0.0-rc1 to 3.0.0-rc2
===================================

* `blosc2_get_slice_nchunks()`, `schunk_get_slice_nchunks()`, and
  `b2nd_get_slice_nchunks()` now return `int64_t` instead of `int`.
  This removes an artificial `INT_MAX` limit on the number of chunks
  reported for large slices.  Because these public signatures changed,
  this is an API/ABI break and callers should be rebuilt against 3.0.0.

* The internal parallel execution model has been reworked around a shared
  managed thread pool.  Instead of owning a private worker pool per
  compression/decompression context, contexts now attach lazily to a pool
  shared by other contexts with the same `nthreads` setting, while
  caller-managed callback threading remains supported as before.  This greatly
  reduces redundant thread creation and idle thread accumulation when many
  contexts coexist, improves scalability and resource usage, and fixes
  reliability problems in downstream workloads such as python-blosc2 that
  create large numbers of arrays/contexts over time.  The new queue-based
  scheduling model also supports true concurrent submissions to the same pool.

* Landed a broad set of robustness and security hardening fixes in frame,
  schunk, lazy-chunk, metadata, mmap, and getitem paths.  These changes tighten
  bounds checking, reject malformed headers/offset tables/VL-block metadata more
  aggressively, prevent integer overflows and out-of-bounds reads/writes, and
  add regression tests for malformed inputs and edge cases.  Thanks to
  @metsw24-max for many of these.

* Modernized codec dependency handling in CMake.  `lz4`, `zlib-ng`, and
  `zstd` are now resolved either from external packages (when preferred and
  available) or via `FetchContent` using pinned upstream versions, instead of
  being built from vendored in-tree copies.  The optional ZFP plugin is now
  also obtained via `FetchContent` too.  As a result, `blosclz` is now the only
  codec still vendored in-tree.

* Added explicit CMake cache variables for pinned codec versions and local
  source overrides:
  `BLOSC_LZ4_VERSION`, `BLOSC_ZLIBNG_VERSION`, `BLOSC_ZSTD_VERSION`, and the
  matching `BLOSC_*_SOURCE_DIR` variables.

* Improved CMake install/export support for static builds so downstream
  `find_package(Blosc2)` consumers keep working when fetched codec libraries
  are embedded into the Blosc package.

* Embedded third-party headers installed by the CMake package are now placed
  under a Blosc-owned include subtree (`blosc2/thirdparty/...`) instead of the
  top-level include directory, reducing the risk of header name collisions.

* Replaced deprecated `exec_program()` usage in `cmake/FindSIMD.cmake` with
  `execute_process()`, avoiding warnings with newer CMake versions.

* Removed the unmaintained Intel IPP integration.  C-Blosc2 no longer exposes
  a CMake option to enable/disable IPP, does not probe for IPP at configure
  time, and always uses the maintained native codec paths instead.


Changes from 2.23.1 to 3.0.0-rc1
================================

* This release introduces support for variable-length chunks and variable-length
  blocks, which is the main reason for the major version bump.

  Until now, a schunk/frame generally assumed that all chunks shared the same
  logical chunk size, and regular Blosc2 chunks assumed fixed-size internal blocks
  (except for the last remainder block).  In 3.0.0-rc.1, schunks can switch to
  variable chunk sizes when needed, and there is also a new chunk layout for
  variable-length blocks (VL-blocks), where each block can carry a different
  uncompressed size inside the same chunk.

  This is especially useful for workloads made of naturally variable-size pieces
  of data, like strings, records, JSON fragments, or other irregular payloads
  that previously had to be padded, split awkwardly, or stored as independent
  chunks.  The new layout keeps these pieces grouped together while still making
  them individually recoverable.

  Together with this, there are new public APIs for VL-block chunks:
  `blosc2_vlcompress_ctx()`, `blosc2_vldecompress_ctx()`,
  `blosc2_vlchunk_get_nblocks()`, `blosc2_vldecompress_block_ctx()`, and
  `blosc2_schunk_get_vlblock()`.  Lazy loading also works with VL-block chunks,
  so individual blocks can be fetched on demand without materializing the whole
  chunk first.

* The chunk and cframe formats have been extended to represent variable chunk
  sizes, VL-block chunks, and dictionary usage more explicitly.  Forward
  compatibility checks were tightened as part of this work, and regular chunks
  keep their previous stable format version while VL-block chunks use a new one.

* Dictionary compression has been expanded and improved:
  `use_dict` now works with LZ4 and LZ4HC in addition to ZSTD, the dictionary
  state is preserved correctly across chunk compression/decompression, and the
  frame metadata now round-trips the dictionary setting.  There is also a new
  minimum useful dictionary threshold to avoid training or using dictionaries
  that are too small to help.

* The necessary changes for accommodating all these improvements have been fully
  documented in README_CHUNK_FORMAT.md and README_CFRAME_FORMAT.md.  Again,
  care has been taken to ensure that the chunk and frame formats are backward
  compatible with previous versions of C-Blosc2.

* Fixed several safety issues in the core library, as well as in ndcell/ndlz
  plugins.  Thanks to Trail of Bits (in collaboration with Anthropic).

* Additional compatibility and portability fixes include better protection
  against unsupported future chunk/frame versions and proper VSX shuffle support
  detection on big-endian ppc64.  Thanks to @AutoJanitor for these.


Changes from 2.23.0 to 2.23.1
=============================

* Fix some memory leaks/undefined behaviour
* Allow resizing of empty arrays
* `filters_meta` (interpreted as number of bytestreams) for the byteshuffle filter


Changes from 2.22.0 to 2.23.0
=============================

* Changes to allow use of miniexpr. This breaks the ABI as a public struct has an additional field.
* Changes to enable blosc2-openzl plugin


Changes from 2.21.3 to 2.22.0
=============================

* `b2nd_squeeze` and `b2nd_squeeze_index` now return views and their signatures have consequently changed.
* bug fix for indexing `[ndim - 1]` which caused an error when `ndim` is 0

Changes from 2.21.2 to 2.21.3
=============================

* Increase MAX_DIMS from 8 to 16
* Fix compatibility with glibc v2.42
* Bug fix in ``unidim_to_multidim``

Changes from 2.21.1 to 2.21.2
=============================

* Allocate strides array on stack if ndim <= B2ND_MAX_DIM in unidim_to_multidim.
  Should allow to speed up code.  Thanks to Barak Ugav.
* Handle frame_to_schunk failure in schunk_open. Thanks to Barak Ugav.
* Fix fastpath decision logic for ndarray slicing. Thanks to Preeyan Parmar.

Changes from 2.21.0 to 2.21.1
=============================

* Fixed a regression introduced in PR #682 causing incompatibility
  at least with Fedora and Gentoo.  Fixed in PR #690. Thanks to
  Michał Górny (@mgorny) for reporting and Teodor Tsirpanis
  (@teo-tsirpanis) for the actual fix.

* Restrict overmatching MACH ifdef to only trigger on OSX and Mach.
  Thanks to Maximilian Downey Twiss (@Zopolis4) for the PR (#688).

Changes from 2.20.0 to 2.21.0
=============================

* New public API `b2nd_save_append`. It is useful for appending a b2nd
  array into a file. Thanks to Barak Ugav (@barakugav) for the PR (#683).

* Added new public APIs for the shuffling filters:
  * `blosc2_shuffle`
  * `blosc2_unshuffle`
  * `blosc2_bitshuffle`
  * `blosc2_bitunshuffle`

  Thanks to Theodore Tsirpanis (@teo-tsirpanis) for the PR (#681).

* Fix a potential nullptr exception on `b2nd_create_ctx` with null storage.
  Thanks to Barak Ugav (@barakugav) for the PR (#684).

* The CMake dependency acquisition has been improved.
  Thanks to Theodore Tsirpanis (@teo-tsirpanis) for the PR (#682).

* Now, a blosc/config.h is generated in the binary directory. Fixes
  failures when configuring from the same source directory in parallel.
  Thanks to Theodore Tsirpanis (@teo-tsirpanis) for the PR (#679).


Changes from 2.19.1 to 2.20.0
=============================

* Extended `b2nd_expand_dims()` to allow for list of axes like NumPy.
  See PR #676. This represents a breaking change for the API, but as
  it was introduced in 2.18.0, it is unlikely to be used in practice.
  Thanks to Luke Shaw (@lshaw8317).

* Fix detection of AVX512 in MSVC. See PR #678.
  Thanks to Theodore Tsirpanis (@teo-tsirpanis).

* Add unified Blosc2::blosc2 CMake target. See PR #677.
  Thanks to Theodore Tsirpanis (@teo-tsirpanis).

* Rename windows pthread functions and blosc_pthread_{xyz}. Fixes #673
  (Duplicate symbols for pthread functions on Windows).
  Thanks to Barak Ugav (@barakugav).


Changes from 2.19.0 to 2.19.1
=============================

* New `blosc2_error_string()` public function for getting the error string
  corresponding to a given error code.  This is useful for debugging purposes.
  Thanks to Barak Ugav (@barakugav).
* Support BLOSC2_ERROR_TUNER in print_error. Thanks to Barak Ugav (@barakugav).
* Eagerly register io_cb's to avoid race. Thanks to Tom Birch (@froody).


Changes from 2.18.0 to 2.19.0
=============================

* New `b2nd_expand_dims()` function for expanding the dimensions of a b2nd array.
  This is useful for adding new dimensions to an existing b2nd array, e.g.,
  when you want to add a new dimension to a 2D array to make it 3D.
  Thanks to @lshaw8317 for the PR (#666 and #667).

* New internal view object that allows accessing the data in a b2nd array
  without copying it.  The new `b2nd_expand_dims()` function makes use of this.
  In the future, it can also be useful for implementing e.g. a view on a slice
  of a b2nd array.

Changes from 2.17.1 to 2.18.0
=============================

* New `b2nd_concatenate()` function for concatenating two b2nd arrays.
  See PR #661 and #663.
* Flush modified pages only in write mode for mmap files. Thanks to Jan Sellner.


Changes from 2.17.0 to 2.17.1
=============================

Several fixes affecting uninitialized memory access and others:

* Fix uninitialized memory access in newly added unshuffle12_sse2 and unshuffle12_avx2 functions
* Fix unaligned access in _sw32 and sw32_
* Fix DWORD being printed as %s in sprintf call
* Fix warning on unused variable (since this variable was only being used in the linux branch)
* `splitmode` variable was uninitialized if goto was triggered

See PR #658.  Many thanks to @EmilDohne for this nice job.


Changes from 2.16.0 to 2.17.0
=============================

* New b2nd_copy_buffer2() function for copying buffers with typesizes
  larger than 255.  The previous b2nd_copy_buffer() function is now
  deprecated and will be removed in a future release.

* Support repeated values larger than 8-bit, also for n-dim arrays.
  This is useful for compressing arrays with large runs of repeated
  values, like in the case of images with large areas of the same color.

* Fix a leak in the pthreads emulation for Windows.  Fixes #647.
  Thanks to @jocbeh for the report and fix (#655).

* Update zstd to 1.5.7.  Thanks to Tom Birch.

* Add BLOSC2_MAXTYPESIZE constant.

### Deprecated Functions

- `int b2nd_copy_buffer(...)` is deprecated and will be removed in
  a future release. Please use `b2nd_copy_buffer2(...)` instead.


Changes from 2.15.2 to 2.16.0
=============================

* Use _fseeki64/_ftelli64/_stat64 on Windows for large file (>2 GB) support.
  Thanks to Abhi Jaiantilal (@ajaiantilal) for the report and help.
* Add 12-byte unshuffle for avx2. Thanks to Tom Birch (@froody).
* Add 12-byte sse2 unshuffle implementation. Thanks to Tom Birch (@froody).
* Better description of the Blosc2 format as a whole.


Changes from 2.15.1 to 2.15.2
=============================

* Support wasm32 by disabling ZLIB WITH_OPTIM option. Thanks to Miles Granger.

* Avoid rip-relative addressing for OSX x86_64. Thanks to Miles Granger.

* Added support for nvcc (NVidia Cuda Compiler) in CMake. Thanks to @dqwu.

* Fix public include directories for blosc2 targets. Thanks to Dmitry Mikushin.

* Fix ub in shuffle and unshuffle by marking _dst non-const. Thanks to Emil Dohne.


Changes from 2.15.0 to 2.15.1
=============================

* Do not pass `-m` flags when compiling `shuffle.c`. This prevents the
  compiler from incidentally optimizing the code called independently
  of the runtime CPU check to these instruction sets, effectively
  causing `SIGILL` on other CPUs.  Fixes #621.  Thanks to @t20100 and @mgorny.

* Internal LZ4 sources bumped to 1.10.0.

* Allow direct loading of plugins by name, without relying on
  the presence of python. Thanks to @boxerab.

* Add `b2nd_nans` method (PR #624). Thanks to @waynegm.


Changes from 2.14.4 to 2.15.0
=============================

* Removed some duplicated functions. See https://github.com/Blosc/c-blosc2/issues/503.

* Added a new io mode to memory map files. This forced to change the `io_cb` read API.
  See https://github.com/Blosc/c-blosc2/blob/main/tests/test_mmap.c to see an example on
  how to use it.

* Updated the `SOVERSION` to 4 due to the API change in `io_cb` read.

* Added functions to get cparams, dparams, storage and io defaults respectively.

* Internal zstd sources updated to 1.5.6.

* Fixed a bug when setting a slice using prefilters.


Changes from 2.14.3 to 2.14.4
=============================

* Bumped SONAME due to recent API changes. See https://github.com/Blosc/c-blosc2/issues/581.


Changes from 2.14.2 to 2.14.3
=============================

* More fixes for internal fuzzer.


Changes from 2.14.1 to 2.14.2
=============================

* Fixes for CVE-2024-3203 and CVE-2024-3204.


Changes from 2.14.0 to 2.14.1
=============================

* When loading plugins, first try with `python` and then `python3`.
  This is because many linux distros do not have `python` as a
  symlink to `python3` anymore.


Changes from 2.13.2 to 2.14.0
=============================

* Fixed a bug preventing buffers to be appended to empty (0-sized) b2nd arrays.

* New acceleration path for `b2nd_append()`.  This new path is
  much faster (up to 4x) than the previous one, specially for large arrays.
  See `bench/bench_stack_append.c` for the bench of use.

* New examples for using the `b2nd_set_slice_cbuffer()` and
  `b2nd_append()` functions for adding data into existing b2nd arrays.
  See `examples/example_stack_images.c`.

* Now, ``python3`` is used for finding plugins instead of ``python``.
  This is because many linux distros do not have ``python`` as a symlink
  to ``python3`` anymore.

* New round of fixing warnings.  Now, C-Blosc2 should be relatively free of them.

* Small performance tweak for clevel 1 in BloscLZ codec.

* Fixed a leak in frame code.  Closes #591.  Thanks to @LuMingYinDetect.

* Disable shuffle repeat in filters pipeline.  This was broken
  since the initial implemented, and it was never documented.
  Also, compression ratios do not seem to be improved in our experiments,
  so this capability has been removed completely.

* Support for new Intel compilers (2023.0.1 and on).  Fixes #533.
  Thanks to Nick Papior.


Changes from 2.13.1 to 2.13.2
=============================

* Better checking for `SSSE3` availability in Visual Studio.  Probably fixes #546 too.
  Thanks to @t20100 (Thomas Vincent) for the PR (#586).

* Documented the globally registered filters and codecs.  See:
  https://www.blosc.org/c-blosc2/reference/utility_variables.html#codes-for-filters
  https://www.blosc.org/c-blosc2/reference/utility_variables.html#compressor-codecs


Changes from 2.13.0 to 2.13.1
=============================

* Removed private include in `b2nd.h`. This fixes issue #579.


Changes from 2.12.0 to 2.13.0
=============================

* Added a new BLOSC_FILTER_INT_TRUNC filter for truncating integers to a
  given number of bits.  This is useful for compressing integers that are
  not using all the bits of the type.  See PR #577.

* Optimized zstd, specially when using dicts. See PR #578.

* Initialize grok library when loading the plugin. This is needed for other plugins
  to be able to use it without the need of importing the package.


Changes from 2.11.3 to 2.12.0
=============================

* New `blosc2_get_slice_nchunks` function for getting the unidimensional chunk indexes of a Blosc2 container slice.

* Globally registered new codec `grok`. This will be loaded dynamically.


Changes from 2.11.2 to 2.11.3
=============================

* Frames accept now typesizes that are larger than 255 (and up to 2**31).
  See https://github.com/PyTables/PyTables/issues/1086.  Thanks to
  @chris-allan for the report.

* AVX512 runtime dispatching has been fixed (basically disabled) for GCC
  versions <= 10.

* Use typedef for blosc_timestamp_t.  Thanks to Magnus Ulimoen.


Changes from 2.11.1 to 2.11.2
=============================

* Added support for ARMv7l platforms (Raspberry Pi).  The NEON version
  of the bitshuffle filter was not compiling there, and besides it offered
  no performance advantage over the generic bitshuffle version (it is 2x to
  3x slower actually). So bitshuffle-neon.c has been disabled by default in
  all ARM platforms.

* Also, unaligned access has been disabled in all ARM non-64bits platforms.
  It turned out that, at least the armv7l CPU in Raspberry Pi 4, had issues
  because `__ARM_FEATURE_UNALIGNED` C macro was asserted in the compiler
  (both gcc and clang), but it actually made binaries to raise a "Bus error".

* Thanks to Ben Nuttall for providing a Raspberry Pi for tracking down these
  issues.


Changes from 2.11.0 to 2.11.1
=============================

* Fix ALTIVEC header.  Only affects to IBM POWER builds. Thanks to
  Michael Kuhn for providing a patch.


Changes from 2.10.5 to 2.11.0
=============================

* New AVX512 support for the bitshuffle filter.  This is a backport of the upstream
  bitshuffle project (https://github.com/kiyo-masui/bitshuffle).  Expect up to [20%
  better compression speed](https://github.com/Blosc/c-blosc2/pull/567#issuecomment-1789239842)
  on AMD Zen4 architecture (7950X3D CPU).

* Add c-blosc2 package definition for Guix.  Thanks to Ivan Vilata.

* Properly check calls to `strtol`.  Fixes #558.

* Export the `b2nd_copy_buffer` function. This may be useful for other projects
  dealing with multidimensional arrays in memory. Thanks to Ivan Vilata.

* Better check that nthreads must be >= 1 and <= INT16_MAX.  Fixes #559.

* Fix compile arguments for armv7l. Thanks to Ben Greiner.


Changes from 2.10.4 to 2.10.5
=============================

* Fix a variable name in a test that was causing a segfault in some platforms.

* Change tuner's functions signature to return always an error code.  This allows
  for better error checking when using pluggable tuners in Blosc2.

* Do checks when creating contexts.


Changes from 2.10.3 to 2.10.4
=============================

* Remove duplicated tune initialization since it is already done in blosc2_create_cctx.
  Thanks to Marta Iborra

* Typos fixed.  Thanks to Dimitri Papadopoulos.


Changes from 2.10.2 to 2.10.3
=============================

* Globally registered new codec `openhtj2k`. This will be loaded dynamically. See PR #557.

* Added a `BLOSC_INFO` macro for details on compression params.

* Added `get_blocksize.c` example on automatic blocksizes.

* Warning fixes.

* Fixes for mingw.


Changes from 2.10.1 to 2.10.2
=============================

* Several fixes for the CMake system.  Thanks to Axel Huebl. See PR #541 and #542.

* Several fixes for mingw platform.  Thanks to Biswapriyo Nath.  See PR #540 and #543.


Changes from 2.10.0 to 2.10.1
=============================

* `blosc2_remove_urlpath(const char *urlpath)` does not return an error
  when path does not exist.

* Changes in CMake installer to conserve targets and properties
  on install, so CMake users do not need to write `FindBlosc2.cmake`
  files anymore.  This also helps to preserve transitive dependencies on
  CMake targets, especially useful for fully static builds, e.g., for
  Python wheels.  Thanks to @ax3l (Axel Huebl). See PR #537.

* Fix new typos.  Thanks to @DimitriPapadopoulos. See PR #538.


Changes from 2.9.3 to 2.10.0
============================

* bytedelta filter has been fixed. For backward compatibility, the old
  bytedelta filter is still available as `BLOSC_FILTER_BYTEDELTA_BUGGY`
  symbol, with the same ID (34) than before.  The new, fixed bytedelta
  filter has received a new ID (35) and it can be used via the usual
  `BLOSC_FILTER_BYTEDELTA` symbol. That means that old data written with
  the buggy bytedelta filter should be decompressed without issues.
  Thanks to @foody (Tom Birch) for the fix. See #531, #532 for more info.

* Filter buffers are correctly cycled now.  Now it is possible to use e.g.
  shuffle and bitshuffle filters in the pipeline.  Thanks to @foody (Tom Birch)
  for the fix.  See #528 and PR #530.

* Assorted fixes for allowing better inclusion in external projects.
  Thanks to @ax3l (Axel Huebel). See #525, #527 and #529.

* Minor fixes in the documentation.  Thanks to @ivilata (Ivan Vilata).
  See #523.


Changes from 2.9.2 to 2.9.3
===========================

* Thanks to Dimitri Papadopoulos for an extensive set of improvements in
  documentation and code.

* `load_lib` is now a private function. Before was public, but
  never meant to be.

* Several fixes for bugs discovered by the fuzzer.


Changes from 2.9.1 to 2.9.2
===========================

* Now is possible to register the same plugin (as long as they have the same
  ID *and* name) without errors.  This is useful for registering the same
  plugin without worrying on whether it has been registered already.

* Improved detection of dynamic plugin locations.  Now they must implement
  `plugin_module.print_libpath()` as the canonical way to find the path for
  the dynamic library plugin.

* The `blosc2_static` has gained the cmake POSITION_INDEPENDENT_CODE property.
  This should allow to use the static library in more situations.

* `BLOSC_STUNE` is defined in `blosc2.h` now.  Fixes #481.  Thanks to
  @DimitriPapadopoulos.

* Fixed an issue when having incompressible data in combination with lazy_chunks.

* Fix linking with static -DBUILD_STATIC=0. Fixes #480.

* Visual Studio 2010 (version 10.0) has been deprecated.  Now, users will
  need to use Visual Studio 2012 (version 11.0) or later.

* Many small fixes and code improvements.  Thanks to @DimitriPapadopoulos,
  @bnavigator.


Changes from 2.9.0 to 2.9.1
===========================

* Allow the use of BTUNE by detecting the ``BTUNE_BALANCE`` environment
  variable.


Changes from 2.8.0 to 2.9.0
===========================

* Dynamic plugins as Python wheels are supported now!
  This new feature allows for creating plugins in C, distribute
  them as wheels, and load them dynamically in runtime.
  Small example at https://github.com/Blosc/blosc2_plugin_example

* BloscLZ can achieve more speed in clevel 1 now.

* Internal Zstd sources updated to latest 1.5.5 version.

* Copyright notice updated.  Thanks to @DimitriPapadopoulos.


Changes from 2.7.1 to 2.8.0
===========================

* New bytedelta filter added.  SIMD support for Intel and ARM platforms is there.
  We have blogged about this: https://www.blosc.org/posts/bytedelta-enhance-compression-toolset.rst
  Thanks to Aras Pranckevičius for inspiration and initial implementation.

* Minor improvements in BloscLZ, leading to better compression ratios in general.
  BLoscLZ version bumped to 2.5.2.

* Updated internal zlib-ng to 2.0.7.

* Used `const` qualifier where possible in b2nd.  Thanks to @cf-natali.


Changes from 2.6.1 to 2.7.1
===========================

* Caterva has been merged and carefully integrated in C-Blosc2 in the new b2nd interface.
  For more info on the new interface, see https://www.blosc.org/c-blosc2/reference/b2nd.html.
  Thanks to Marta Iborra, Oscar Guiñón, J. David Ibáñez and Francesc Alted.  Also thanks to
  Aleix Alcacer for his great work in the Caterva project.

  We have a blog about this: https://www.blosc.org/posts/blosc2-ndim-intro

* Updated internal zstd sources to 1.5.4.  Thanks to Dimitri Papadopoulos.

* `blosc2_schunk_avoid_cframe_free` and `blosc2_schunk_append_file` are exported as public functions now.
  Thanks to @bnavigator.

* BloscLZ codec is now treated exactly the same as LZ4.  Before BloscLZ was considered less capable of reaching
  decent compression ratios, but this has changed quite a bit lately, so there is no point in treating both differently.

* Fixed some leaks, mainly on the test suite.

* Fixed quite a bit of compiler warnings.


Changes from 2.6.0 to 2.6.1
===========================

* Add support for macos universal2 binaries (arm64+x86_64 build). Thanks to Thomas Vincent.


Changes from 2.5.0 to 2.6.0
===========================

* [API] Now it is possible to pass filter ID to a User Defined Filter.

* Unified convention for BLOSC_SPLITMODE environment variable in Blosc
  and Blosc2. The list of valid values is "ALWAYS", "NEVER", "AUTO" and
  "FORWARD_COMPAT" now.

* Unified convention for BLOSC_SPLITMODE enum in Blosc and Blosc2 headers.


Changes from 2.4.3 to 2.5.0
===========================

* Fixed a nasty bug that prevented retrieving data correctly with large super-chunks (> 2^31 elements).

* Fixed an issue in `blosc2_schunk_get_slice_buffer()` in the interpretation of the `stop` param.
  Now `stop` is not part of the selected slice (as advertised).

* Now `blosc2_create_cctx()` supports the same environment variables than `blosc2_compress()`.

* Now `blosc2_create_dctx()` supports the same environment variables than `blosc2_decompress()`.

* Added support for the split mode to be serialized in cframes/sframes.

* A new `splitmode` field has been added to the `blosc2_schunk` structure.

* Changed some fields in `blosc2_preparams` and `blosc2_postparams` structs:
  * `in` -> `input`
  * `out` -> `output`
  * `out_size` -> `output_size`
  * `out_typesize` -> `output_typesize`
  * `out_offset` -> `output_offset`
    This was needed to allow Cython to map the fields (`in` is a reserved word in Python).

* Disabled maskout reads in `blosc2_schunk_get_slice_buffer()` as they are not faster than getitem there.

* Add an intermediate block size in its automatic calculation based on `clevel`.


Changes from 2.4.2 to 2.4.3
===========================

* Disable automatic split of blocks when not using shuffle.  Experiments are showing that cratio is suffering too much, specially when using BloscLZ.

* Changed xxhash.h and xxhash.c to the newest version.  Thanks to Dimitri Papadopoulos.


Changes from 2.4.1 to 2.4.2
===========================

* Fixed BLOSC1_COMPAT mode.  If the symbol `BLOSC1_COMPAT` is defined, one should actually get a correct map for the BLOSC1 API now.  Thanks to @MehdiChinoune for pointing this out.

* Optimizations for `blosc2_schunk_get_slice_buffer()`.  Now more caution has been put in avoiding memcpy's as much as possible.

* Now `blosc2_set_nthreads()` also modifies the schunk compression and decompression defaults.

* Several other fixes, specially when converting schunks to cframe format.


Changes from 2.4.0 to 2.4.1
===========================

* New `blosc2_schunk_avoid_cframe_free()` for avoiding the free of a cframe when destroying a super-chunk.  Mainly useful for situations where you build a super-chunk out of an existing cframe, so you don't want it to be freed automatically.


Changes from 2.3.1 to 2.4.0
===========================

* New `blosc2_schunk_get_slice_buffer()` and `blosc2_schunk_set_slice_buffer()` functions for getting and setting slices from/to a super-chunk.


Changes from 2.3.0 to 2.3.1
===========================

* Support for negative values for BLOSC_TRUNC_PREC filter.  Negatives values mean reduce mantissa precision bits, whereas positive values mean keep precision bits.

* Re-add the check for small buffers and a new test (see https://github.com/Blosc/python-blosc2/issues/46).

* Make `static` a couple of funcs to avoid collisions.  This can be useful in case someone tries to compile both C-Blosc and C-Blosc2 in the same name space (however, don't do that unless you know what you are doing; better use dynamic libraries which allow for a much better name space separation).


Changes from 2.2.0 to 2.3.0
===========================

* [API change] In order to allow to compile with both C-Blosc and C-Blosc2 libraries, a new API has been created for the symbols and function names that had collisions.  Here are the changed symbols and functions:

  * Blosc2 symbols that take different values than in Blosc1:
    - BLOSC_VERSION_MAJOR -> BLOSC2_VERSION_MAJOR
    - BLOSC_VERSION_MINOR -> BLOSC2_VERSION_MINOR
    - BLOSC_VERSION_RELEASE -> BLOSC2_VERSION_RELEASE
    - BLOSC_VERSION_STRING -> BLOSC2_VERSION_STRING
    - BLOSC_VERSION_DATE -> BLOSC2_VERSION_DATE
    - BLOSC_MAX_OVERHEAD -> BLOSC2_MAX_OVERHEAD
    - BLOSC_MAX_BUFFERSIZE -> BLOSC2_MAX_BUFFERSIZE

  * Original Blosc1 API that takes the `blosc1_` prefix:
    - blosc_compress -> blosc1_compress
    - blosc_decompress -> blosc1_decompress
    - blosc_getitem -> blosc1_getitem
    - blosc_get_compressor -> blosc1_get_compressor
    - blosc_set_compressor -> blosc_set_compressor
    - blosc_cbuffer_sizes -> blosc1_cbuffer_sizes
    - blosc_cbuffer_validate -> blosc1_cbuffer_validate
    - blosc_cbuffer_metainfo -> blosc1_cbuffer_metainfo
    - blosc_get_blocksize -> blosc1_get_blocksize
    - blosc_set_blocksize -> blosc1_set_blocksize
    - blosc_set_splitmode -> blosc1_set_splitmode

  * API that has been migrated to blosc2_ prefix
    - blosc_init -> blosc2_init
    - blosc_destroy -> blosc2_destroy
    - blosc_free_resources -> blosc2_free_resources
    - blosc_get_nthreads -> blosc2_get_nthreads
    - blosc_set_nthreads -> blosc2_set_nthreads
    - blosc_compcode_to_compname -> blosc2_compcode_to_compname
    - blosc_compname_to_compcode -> blosc2_compname_to_compcode
    - blosc_list_compressors -> blosc2_list_compressors
    - blosc_get_version_string -> blosc2_get_version_string
    - blosc_get_complib_info -> blosc2_get_complib_info
    - blosc_cbuffer_versions -> blosc2_cbuffer_versions
    - blosc_cbuffer_complib -> blosc2_cbuffer_complib

  It is recommended to migrate to the new API as soon as possible.  In the meanwhile, you can still compile with the previous API (corresponding to C-Blosc2 pre-2.3.0), by defining the `BLOSC1_COMPAT` symbol in your C-Blosc2 app (before including the 'blosc2.h' header).

* Fixed some issues in converting from super-chunks to frames and back.  Now it is possible to do a roundtrip without (known) problems.

* LZ4 codec has been bumped to 1.9.4.


Changes from 2.1.1 to 2.2.0
===========================

* Added new `blosc2_schunk_open_offset()` and `blosc2_schunk_append_file()` functions for being able to open a super-chunk inside of file, and append a super-chunk to the end of an existing file.  See https://github.com/Blosc/c-blosc2/pull/409.

* Protect the update of a field in compression/decompression context.  Fixes issues when compressing/decompressing super-chunks in multi-thread mode.

* Fix issue when inserting a chunk in a super-chunk.  See https://github.com/Blosc/c-blosc2/pull/408.

* Fix issue when appending a special chunk in a super-chunk.  See https://github.com/Blosc/c-blosc2/pull/407.

* Optimized the blockshape calculation when using the ZFP plugin in `BLOSC_CODEC_ZFP_FIXED_RATE` mode.  See https://github.com/Blosc/c-blosc2/pull/406.

* New `blosc2_unidim_to_multidim` and `blosc2_multidim_to_unidim` which are useful for codecs that are meant to deal with multidimensional arrays (like ZFP).

* Another round of squashing warnings has been carried out.  Thanks to Marta Iborra.

* Added locks in situations where different threads were trying to update the same variable.  Thanks to Marta Iborra (and helgrind!).

* Use proper types for native zlib-ng interface.  This allows for linking with zlib-ng native API. Thanks to Klaus Zimmermann.

Changes from 2.1.0 to 2.1.1
===========================

* Fixed a nasty bug introduced in 2.1.0 that affects to the blosclz codec in ARM arch. See https://github.com/Blosc/c-blosc2/issues/392.

* Added support for external zlib-ng (see https://github.com/Blosc/c-blosc2/pull/393).  Thanks to Mark Harfouche.

* Fixed more compiler warnings (https://github.com/Blosc/c-blosc2/pull/394).  Now C-Blosc2 should be relatively free of them.

* Fixed more fuzzer issues.


Changes from 2.0.4 to 2.1.0
===========================

* Support of the [ZFP lossy codec](https://zfp.readthedocs.io/) as a plugin.  This is mainly meant for compressing multidimensional arrays of floating point data, so it is better used in combination with [Caterva](https://github.com/Blosc/caterva).  More info at our blog: https://www.blosc.org/posts/support-lossy-zfp/. Thanks to Oscar Guiñon and Francesc Alted.

* Massive cleanup of warnings.  Thanks to Marta Iborra.

* Fixed some bugs in test updates and insertions in 64-bit super chunks.  Thanks to Francesc Alted.

* Fixed the build on FreeBSD/powerpc64le.  Thanks to @pkubaj.

* Updated internal zstd sources to 1.5.2.

* Updated internal zlib-ng to 2.0.6.


Changes from 2.0.3 to 2.0.4
===========================

* Restored support for type size that is not a divisor of a buffer size for more info.  See #356.

* Implemented a `blosc2_rename_urlpath`, a portable function to rename a file or a full directory.  See #355.

* Several improvements for packaging.  See #354, #357, #359.

* Fixed a bug in BloscLZ codec (bumped to 2.5.1).


Changes from 2.0.2 to 2.0.3
===========================

* Improved BloscLZ codec (bumped to 2.5.0) for achieving better compression ratios on data with high entropy.  Although in general LZ4 still does a better job in this scenario, *BloscLZ* can sometimes achieve better compression ratios.

* Added `blosc2_vlmeta_delete()` for removing vlmeta data.  Thanks to Marta Iborra.

* Update pkg-config file to support blosc2. Fixes #236.  Thanks to Håvard Flaget Aasen.

* Build system: Change hard coded library path with `CMAKE_INSTALL_LIBDIR` CMake variable.  Thanks to Håvard Flaget Aasen.


Changes from 2.0.1 to 2.0.2
===========================

* Fixed data chunk memory leaks in frame (see #335).

* Fixed blosc2_stdio_open never returns NULL if it cannot open file.

* Standardized places for headers in blosc/ and include/ dirs.

* `nthreads` is int16_t everywhere in the API. Fixes #331.

* Add blosc2_remove_urlpath function (see #330).

* Fixed a bug when a lazy_chunk was created from a small, memcpyed chunk.
  (see #329).

* Fixed many issues in documentation (see #333).


Changes from 2.0.0 to 2.0.1
===========================

* The `blosc2_schunk_fill_special` function was not exported,
  so not in the shared library. This has been fixed; see #328.
  Thanks to Mark Kittisopikul.


Changes from 2.0.0.rc2 to 2.0.0 (final)
=======================================

* Now Blosc is always compiled with LZ4. See #324.

* Implemented a system to register plugins (PR #314).
  See our blog at: https://www.blosc.org/posts/registering-plugins.

* Added Blosc Lite version. Just activate `BUILD_LITE` cmake option with:
  `-DBUILD_LITE`.  See #316.

* You can deactivate the plugins by setting cmake option `BUILD_PLUGINS` to OFF.

* Created `include` folder. See #310.

* Moved codecs-registry.h and filters-registry.h to include/blosc2. See #325.

* Fix error in endian-handler function affecting frames metadata. See #320.

* Improved tolerance to Win64 workflows failure. See #319.

* zlib-ng updated to 2.0.5.

* New COMPILING_WITH_WHEELS.rst doc added.


Changes from 2.0.0.rc.1 to 2.0.0.rc2
====================================

* New compatibility with MinGW32/64.  See #302.

* Improved support for AArch64 (aka ARM64), ARMv7l, ARMv6l and powerpc64le.
  See #306. Thanks to Alexandr Romanenko, Mark Kittisopikul and Mosè Giordano
  from the Julia packaging team for their help.

* BloscLZ updated to 2.4.0.  Aligned access in ARM has been enabled, as well
  as other performance improvements.  Expect much better performance,
  specially on ARM platforms (like Apple Silicon).

* Zstd sources updated to 1.5.0.

* zlib-ng sources updated to 2.0.3.


Changes from 2.0.0-beta.5 to 2.0.0.rc.1
=======================================

* [API change] `blosc2_decompress_ctx()` gets a new `srcsize`
  parameter to ensure that it does not read past the end
  of the provided buffer.  See #144.  Thanks to Nathan Moinvaziri
  (@nmoinvaz).

* [BREAKING CHANGE] The format for frames has changed and
  BLOSC2_VERSION_FRAME_FORMAT is now set to 2.  There is no attempt to support
  previous formats, but there will probably be backward compatibility support
  starting from version 2 on.

* New functionality for updating, inserting and deleting chunks in a super-chunk.

* Support for special values. Large sequences of repeated values can be represented
  with an efficient, simple and fast run-length representation, without the need to use
  regular codecs.

* Internal Zstd sources updated to 1.4.9.

* Internal LZ4 sources updated to 1.9.3.

* Internal zlib support is provided now by new zlib-ng 2.0.2 (replacing miniz).

* The support for Snappy codec has been completely removed.  Snappy is a C++
  library, which is not good for a library that aims to be fully pure C.
  Snappy was removed from sources in C-Blosc(1) some years ago, so there
  should not be a lot of data compressed with Blosc/Snappy out there (and
  for the existing ones, a transcoding is always possible using C-Blosc(1)).

* The Lizard codec has been removed.  Lizard is a pretty good one, but it
  looks like it is not timely maintained.  Zstd/Zlib can cover its place pretty
  nicely.

* The split of blocks only happens for BLOSCLZ and LZ4 codecs.  All
  the rest are not split at all.

* Public APIs for frames have been removed.  Frames should be considered an
  storage detail, so having them accessible publicly should only bring
  unnecessary cognitive load.  Care have been carried out so as to ensure
  the same functionality via the super-chunk (schunk) API.

* [FORMAT] New *sparse frame* format for on-disk I/O.  This allows for storing
  data chunks in super-chunks in separate files inside a directory.  The way
  to generate sparse frames is via `storage.contiguous=false` and
  `storage.urlpath=dirname`.  See `README_SFRAME_FORMAT.rst` for details.


Changes from 2.0.0-beta.4 to 2.0.0.beta5
========================================

* The prefilter functionality has been introduced and declared stable.
  With that, you can callback arbitrary functions previous to any filter.
  This can be useful for performing (parallel) computations on chunks.
  For an example of use, see `tests/test_prefilter.c`.

* New blosc2_set_maskout() function to avoid decompressing blocks.  This
  can be handy when it is not needed to decompress all the blocks in a
  chunk. This should be always called before blosc2_decompress_ctx() and
  its effect is reset to the default (decompress all blocks) after that.

* New ALTIVEC optimizations for Power architecture.  These include support
  for both shuffle and bitshuffle filters.  For details, see
  https://github.com/Blosc/c-blosc2/pull/98.  Thanks to Jerome Kieffer
  and ESRF for making this happen.

* New frame_from_bframe() function for getting a `blosc2_frame`
  out of an in-memory serialized frame.

* Zstd codec updated to 1.4.4.


Changes from 2.0.0-beta.3 to 2.0.0-beta.4
=========================================

* New pluggable threading backend.  Instead of having Blosc use its own
  thread pool, you can instead call
  `blosc2_set_threads_callback(threads_callback, callback_data)` to install
  your own threading backend.  This gives Blosc the possibility to use the
  same threading mechanism as one you are using in the rest of your program
  (e.g. OpenMP or Intel TBB), sharing the same threads, rather than starting
  its own threads that compete with yours for the CPU cores. See #PR 81.
  Thanks to Steven G. Johnson.

* The endianness of the platform that is writing the data in chunks is stored
  now in the headers of the chunks.  This info is not used yet, but this
  should allow a good hint for implementing format compatibility among
  platforms with different endianness in other layers.  See PR #84.

* Fixed a nasty bug that prevented frames to go more than 2 GB in size.

* Added a cache for on-disk offsets.  This accelerates the reading of slices
  from disk quite a lot (up to 50% with my benchmarks).

* Zstd codec upgraded from 1.4.0 to 1.4.3.

Changes from 2.0.0-beta.2 to 2.0.0-beta.3
=========================================

* Quick release to fix that beta.2 was tagged on top of a branch, not master.

* The msgpack trailer now properly starts with `0x90 + 4` value, not plain
  wrong `0x09 + 4`.

* Trailer version bumped to 1.


Changes from 2.0.0-beta.1 to 2.0.0-beta.2
========================================

* A new `vlmetalayers` chunk in `schunk` allows to store arbitrary meta-information
  that is up to the user.  If the `schunk` has an attached `frame`, the later
  will be updated accordingly too.  For more info, see PR #74 and docstrings of
  new `blosc2_update_vlmetalayer()` and `blosc2_get_vlmetalayer()` functions.

* Metalayers must now be attached to super-chunks, not frames.  The reason is
  that frames are increasingly treated as a storage specifier (in-memory or
  disk now, but can be other means in the future), whereas the actual API for
  I/O (including metainfo) goes into super-chunks.  See PR #75.

* New frame format documented in
  [README_CFRAME_FORMAT.rst](README_CFRAME_FORMAT.rst). Remember that the frame
  format is not written in stone yet, so some changes may be introduced before
  getting out of beta.

* BREAKING CHANGE: the format for frames has changed and
  BLOSC2_VERSION_FRAME_FORMAT is now set to 1.  There is no attempt to support
  previous formats, but there will probably be backward compatibility support
  starting from version 1 on.

* BREAKING CHANGE: the next APIs have been renamed:
  + blosc2_frame_has_metalayer -> blosc2_has_metalayer
  + blosc2_frame_add_metalayer -> blosc2_add_metalayer
  + blosc2_frame_update_metalayer -> blosc2_update_metalayer
  + blosc2_frame_metalayer -> blosc2_get_metalayer

  Although the API was declared stable in beta.1, the fact that metalayers are
  attached now to super-chunks directly, made this change completely necessary.

* BREAKING CHANGE: the next symbols have been renamed:
  + BLOSC_CPARAMS_DEFAULTS -> BLOSC2_CPARAMS_DEFAULTS
  + BLOSC_DPARAMS_DEFAULTS -> BLOSC2_DPARAMS_DEFAULTS


Changes from 2.0.0a5 to 2.0.0-beta.1
====================================

* The library is called now `blosc2` and not `blosc` anymore.  This is necessary
  so as to prevent collisions with existing `blosc` deployments.

* The `make install` now install all the necessary requirements out-of-the-box.

* Use Intel IPP's LZ4Safe when compressing/decompressing: this provides better
  compression ratios and speed (in some cases).  It is activated automatically
  if Intel IPP is found in the system, but you can always disable it with:
  `cmake -DDEACTIVATE_IPP=ON`

* BREAKING CHANGE: the next API have been made private:
  + blosc2_frame_append_chunk -> frame_append_chunk
  + blosc2_frame_get_chunk -> frame_get_chunk
  + blosc2_frame_decompress_chunk -> frame_decompress_chunk

  Now the appending and retrieval of data in frames should always be made via the frame-backed super-chunk API. The idea is to deduplicate the I/O primitives as much as possible, and the super-chunks are the logical way for doing this.

* BREAKING CHANGE: the next APIs have been renamed:
  + blosc2_get_cparams - > blosc2_schunk_get_cparams
  + blosc2_get_dparams - > blosc2_schunk_get_dparams

* Internal BloscLZ sources bumped to 2.0.0.

* Internal LZ4 sources bumped to 1.9.1.

* Internal Zstd sources bumped to 1.4.0.


Changes from 2.0.0a4 to 2.0.0a5
===============================

- Delta filter now implemented as a XOR instead of a NEG for better numerical
  stability.

- Zstd dictionaries are supported.  This allows for (much) better compression
  ratios when using small blocksizes, while improving compression speed.

- Performance upgrades in the BloscLZ codec, specially for decompression
  in ARM architectures.

- Preliminary support for Neon instruction set in ARM CPUs.  Shuffle seems
  to work well, but still some issues with bitshuffle.

- Internal LZ4 sources bumped to 1.8.2.

- Internal Zstd sources bumped to 1.3.4.


Changes from 2.0.0a3 to 2.0.0a4
===============================

- New filter pipeline designed to work inside a chunk.  The pipeline has a
  current capacity of 5 slots, and is designed to apply different filters
  sequentially over the same chunk.  For this, a new extended header for the
  chunk has been put in place (see README_HEADER.rst).

- New delta filter meant to work inside a chunk.  Previously delta was
  working inside a super-chunk, but the new implementation is both faster and
  simpler and gets better compression ratios (at least for the tested datasets).

- New re-parametrization of BloscLZ for improved compression ratio
  and also more speed (at least on modern Intel/AMD CPUs).  Version
  for internal BloscLZ codec bumped to 1.0.6.

- Internal zstd sources bumped to 1.3.0.

- The BLOSC2_MAX_OVERHEAD symbol is always 32 bytes, not 16 as in Blosc1.
  This is needed in order to allow buffers larger than 32 bits (31 actually :).


Changes from 2.0.0a2 to 2.0.0a3
===============================

* New blosc2_create_context() and blosc2_free_context() for creating
  contexts so that Blosc can be used from threaded applications
  without the global lock. For now contexts can be only used from
  blosc2_compress_ctx() and blosc2_decompress_ctx() (see below).

* The blosc_compress_ctx() and blosc_decompress_ctx() have been
  replaced by blosc2_compress_ctx() and blosc2_decompress_ctx() that
  do accept actual contexts.

* Added support for new Zstd codec (https://github.com/Cyan4973/zstd).
  This is a new compressor by Yann Collet, the author of LZ4 and
  LZ4HC.  For details on Zstd, see this nice intro:
  https://fastcompression.blogspot.com/2015/01/zstd-stronger-compression-algorithm.html.

* The blosc2_append_chunk() has been removed.  This is this because an
  existing chunk may not fulfill the sequence of filters in super
  header.  It is best that the user will use blosc2_schunk_append_buffer()
  and compress it internally.

* The split of blocks only happens for BLOSCLZ and SNAPPY codecs.  All
  the rest are not split at all.  This allows for faster operation for
  the rest of codecs (most specially zstd).

* The internal zlib 1.2.8 sources have been replaced by the miniz
  library, which is meant to be fully compatible with Zlib, but much
  smaller and besides tends to be a bit faster.  Also, miniz is
  preferred to an external Zlib.

* The internal Snappy sources have been removed.  If the Snappy library
  is found, the support for it is still there.

* Internal LZ4 sources upgraded to 1.7.1.


Changes from 2.0.0a1 to 2.0.0a2
===============================

* The delta filter runs inside of the compression pipeline.

* Many fixes for the delta filter in super-chunks.

* Added tests for delta filter in combination with super-chunks.
