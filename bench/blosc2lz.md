# Blosc2LZ

Blosc2LZ is a built-in adaptive codec. It chooses byte shuffle, byte shuffle with ByteDelta, or bitshuffle for each block. Each block has one stream. Raw blocks stay in input order. All levels use the same internal LZ format with extended lengths for long literals and matches.

Select `"blosc2lz"` or `BLOSC_BLOSC2LZ` (codec ID 6). The beta reports `1.0.0beta1` through `blosc2_get_complib_info()`. The Blosc2 chunk header uses compressor format 5 and codec format version 1. Readers need Blosc2LZ support. Use BloscLZ when a reader only supports earlier releases.

```c
#include "blosc2.h"
#include <string.h>

blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
cp.compcode = BLOSC_BLOSC2LZ;
cp.clevel = 6;
cp.typesize = sizeof(double);
cp.nthreads = 12;
memset(cp.filters, 0, sizeof(cp.filters));
blosc2_context *cc = blosc2_create_cctx(cp);
```

Clear the default shuffle filter as shown above and leave metadata at zero. The codec rejects outer filters, prefilters and forced splitting. Leave `blocksize` at zero for automatic sizing. Decompression needs no level setting.

Blosc2LZ shares the match search with BloscLZ. It repurposes two control codes left unused by the six-byte minimum match. One allows a single header byte to describe up to 63 literal bytes. The other selects a 16-bit length for matches of 265 bytes or more, saving an escape byte.

| Level | Encoder |
|---|---|
| 0 | Existing Blosc copy path |
| 1–2 | Fast LZ search at inner levels 1 and 3, with a bitshuffle preview |
| 3 | Specialized LZ9 search on blocks that pass the preview |
| 4 | Drop the preview rejection and try LZ even on noisy blocks |
| 5 | Allow sparse gaps and separate gap and value streams |
| 6 | Also try independent byte planes directly when the low bytes look noisy and the final byte is predictable |
| 7 | Add one-byte palettes and retry independent planes if the first payload exceeds 75% of the block |
| 8 | Lower the plane retry threshold to 50% |
| 9 | Lower the threshold to 25% |

The ByteDelta sample budget is 256 bytes at levels 1–3, 512 at 4–5 and 1,024 at 6–9. The encoder samples 64 elements to choose the shuffle. A plane is repetitive if at least 58 of 63 adjacent pairs are equal. When no busy plane has stable bits to isolate, the encoder prefers bytes if half the planes are repetitive. Levels 3–9 raise that threshold to three quarters unless a plane is constant or a busier plane has at least eight equal pairs.

At levels 1–5, Blosc2LZ checks two-byte elements for the pattern common in BF16 weights. When the low bytes look noisy and signs vary within a narrow exponent range, it tries lossless NF12 packing (mode 5). Eight words normally take 12 bytes. Groups outside the exponent window escape verbatim. Eligible BF16 matrix operations can consume these groups directly, even when other blocks in the same chunk use ordinary compression.

At levels 6–9, if the layout favors bitshuffle and the outer bit planes both fail the LZ1 preview, the encoder checks the first 64 elements. The shortcut requires all bits to vary and at least 32 distinct byte differences in each lower plane, with 2–31 distinct differences in the final plane. It tries independent byte planes before the full bitshuffle and LZ pass. If this shrinks the block, it can skip the full pass. Otherwise LZ gets a chance. Levels 7–9 also try planes when LZ fails. The shortcut and the early sparse path can miss smaller LZ results, so higher levels do not guarantee smaller output.

Starting at level 5 the encoder can skip the full-block LZ pass when a sample predicts sparse data in an available layout. It accepts this early result only if the raw gap and value pairs occupy at most one sixth of the input and compressing them saves about one eighth or more, including the header. This shortcut can miss a smaller full-block LZ representation. Otherwise candidates compete on actual payload size.

The one-byte probe looks at the original data before differencing can turn an isolated nonzero into two changes. It samples four spans of 64 bytes, tries sparse encoding at 205 or more zeros and otherwise tries a palette at 16 or fewer symbols from level 7. Starting at level 5 the encoder can also encode sparse byte differences on one-byte inputs.

For multi-byte elements, an LZ payload at most 25% of the input leaves room to try sparse encoding where the plane retry would normally stop. Four windows of 32 elements estimate how many nonzero bytes remain with and without ByteDelta. If at least seven eighths of the bytes would be zero, Blosc2LZ tries the sparser layout across the concatenated byte planes. Each nonzero is stored as a gap and a value, with a continuation for every 255 zeros. The sparse payload can also be tried when the caller's output buffer was too small for the initial LZ result.

Mode 4 separates gap bytes from values so that similar label transitions can match even when their positions differ. Each stream uses extended LZ tokens only if they save space. The six-byte header contains three little-endian uint16 lengths in order, the original gap bytes, the number of values and the stored gap bytes. The rest of the payload after the stored gaps holds the values. A stored length equal to its original length denotes raw bytes.

The plane alternative uses byte shuffle and the adaptive ByteDelta probe even if the first pass selected bitshuffle. Each complete plane with 256 to 16,777,215 bytes gets the same four-window sample. With 2–134 observed symbols and fewer than 220 equal adjacent pairs it tries four-stream Huffman coding. Other planes try extended LZ tokens. Either can fall back to raw bytes.

The standalone Huffman coder stores the first byte literally so an initial ByteDelta value need not enlarge the alphabet. It shares one canonical codebook across four contiguous streams. Codes are at most 11 bits long. No Zstd library is needed.

The decoder builds one 8 KiB table per Huffman payload. It uses the compressed size to estimate the average bits per symbol, including the codebook. At 6 bits or more it decodes one symbol per lookup. Below 6 bits it combines pairs that fit in 11 bits. If every pair fits, each lookup always writes two symbols. Otherwise, below 3.5 bits it also combines triples that fit. These choices affect only the decoder and require no extra bits in the payload.

The four streams share one output offset when every lookup emits the same number of symbols. When that number varies, each stream advances its own output pointer. On supported x86-64 builds, the encoder and decoder select BMI2 shifts at runtime. Both paths use the same format.

Planes with 224–255 zeros in the sample can also try signed steps. A single byte encodes a gap of up to 126 zeros followed by +1 or −1. A zero token skips 127 zeros. Token 255 introduces a gap byte and another nonzero value. Both sparse formats omit trailing zeros.

Direct Huffman coding needs at least one bit per byte. When at least two thirds of the sample is zero, the entropy path first tries combining signed steps with Huffman coding. The step stream must be at least 256 bytes and at most one third of the original plane. The encoder keeps this representation only when it also shrinks the step stream, including its length field.

## Reproduce the six real inputs

Run from the repository root with CMake, a C compiler, Python 3, NumPy and curl. The [input script](blosc2lz/inputs.py) checks cached files against their SHA-256 hashes and downloads missing arrays. A cold cache needs about 740 MiB. Omit `--fetch` to generate only the three local 16 MiB controls. Add `-DDEACTIVATE_ZSTD=ON -DBUILD_PLUGINS=OFF` to test the minimal configuration.

| Input | Data |
|---|---|
| xgc, iden | XGC FP64 potential and ion density |
| miranda | Miranda FP64 density |
| qwen, gpt2 | Qwen2.5-7B BF16 down projection and GPT-2 FP32 token embeddings |
| terrain8 | 2,048 × 2,048 signed 16-bit crop of the SRTM N46E007 tile |
| switch2, switch4, switch8 | Synthetic inputs with changing bit patterns across blocks |

```sh
set -eu
work=$(mktemp -d)
cmake -S . -B "$work/build" -DCMAKE_BUILD_TYPE=Release \
    -DBUILD_TESTS=ON -DBUILD_BENCHMARKS=ON -DBUILD_EXAMPLES=OFF
cmake --build "$work/build" --target bench_blosc2lz test_blosc2lz -j8
ctest --test-dir "$work/build" -R '^test_blosc2lz$' --output-on-failure
python3 bench/blosc2lz/inputs.py "$work/inputs" --fetch
for input in xgc iden miranda qwen gpt2 terrain8; do
    case "$input" in
        xgc|iden|miranda) width=f64 ;;
        qwen|terrain8) width=u16 ;;
        gpt2) width=f32 ;;
    esac
    for seed in 1 2 3; do
        "$work/build/bench/bench_blosc2lz" "$width" "$work/inputs/$input" 12 "$seed" 8192 \
            > "$work/$input-$seed.csv"
    done
done
echo "$work"
```

The harness takes the element width, raw file, threads, trial-order seed and chunk size in KiB. Use `u8` for one-byte data. It runs all nine levels, warms up both directions and checks decoded bytes. Rates are median decimal GB/s of original data over three encode and five decode passes. Compare the median across seeds per level and input. The CSV's first field identifies the width argument, so keep the input name in the filename.

## Entropy coding comparison

The [decoder comparison](results-blosc2lz/huffman-decoder.md) covers levels 8 and 9 at one thread and full concurrency on the M4 Pro, Ryzen 7 7800X3D and Core i9-13900K. It includes a [follow-up on the optimized loops](results-blosc2lz/huffman-decoder.md#fixed-and-variable-output-loops). The [initial Huffman experiments](results-blosc2lz/huffman.md) also compare against Zstd's internal Huffman routines.

## Internal LZ comparison

The [paired measurements](results-blosc2lz/internal-lz.csv) compare revision `d7d3a3fd` with the internal LZ format at all levels. Both builds used 8 MiB chunks, automatic block sizing and no outer filters. The six real inputs above ran at one thread and at full concurrency on each CPU. The x86 single-thread runs used CPU 0.

Each real input and level has six alternating pairs. Single-thread timings alternated the two libraries in one process. Full-thread timings used separate benchmark processes with matching seeds. The `check` columns give a second full-thread measurement with 20 pairs in one process. The `long` columns cover selected cases, including all full-thread slowdowns of at least 5% in either run, with at least 512 MiB processed per timing. Rates are medians. Percentage changes are medians of paired changes, so they can differ from the change between the two displayed rates.

The synthetic rows use 8 MiB of one-byte elements and 16 single-thread pairs. `runN` repeats each random byte N times. `litN` alternates N random bytes with 96 zero bytes. These stress the match and literal length boundaries. For example, `lit64` at level 1 improved ratio by 1.38% and reduced decode speed by 24.7% on M4 Pro, 7.2% on Zen 4 and 0.5% on the i9-13900K.
