# Adapt2 proof of concept

Adapt2 uses one stream per block. It shares Adapt1's automatic selection of byte shuffle, byte shuffle with ByteDelta, or bitshuffle. Raw blocks stay in input order. Blosc2LZ is internal and uses the BloscLZ level 9 match search with extended lengths for long literals and matches.

The codec ID (43) and stream format are experimental. Use a matching build to read these chunks. Adapt1 and ordinary BloscLZ retain their existing formats.

```c
#include "blosc2.h"
#include "blosc2/codecs-registry.h"
#include <string.h>

blosc2_cparams cp = BLOSC2_CPARAMS_DEFAULTS;
cp.compcode = BLOSC_CODEC_ADAPT2;
cp.clevel = 6;
cp.typesize = sizeof(double);
cp.nthreads = 12;
memset(cp.filters, 0, sizeof(cp.filters));
blosc2_context *cc = blosc2_create_cctx(cp);
```

Leave metadata at zero. The codec rejects outer filters, prefilters and forced splitting. Automatic block sizing follows Adapt1. Decompression needs no level setting.

| Level | Encoder |
|---|---|
| 0 | Existing Blosc copy path |
| 1–5 | BloscLZ levels 1, 3, 5, 7 and 9 respectively, with the outer level controlling filter sampling |
| 6 | Blosc2LZ with the level 9 filter probe |
| 7 | Also try sparse gaps on whole blocks and a packed palette on one-byte elements |
| 8 | Also try separate gap and value streams. Try independent byte planes, including sparse signed steps, if the best payload still exceeds 75% of the block |
| 9 | Keep the separated streams and extend the plane retry to payloads over 25% of the block |

At levels 8 and 9 the encoder can skip the full-block Blosc2LZ pass when a sample predicts sparse data in an available layout. It accepts this early result only if the raw gap and value pairs occupy at most one sixth of the input and compressing them saves about one eighth or more, including the header. This shortcut can miss a smaller full-block LZ representation. Otherwise candidates compete on actual payload size.

The one-byte probe looks at the original data before differencing can turn an isolated nonzero into two changes. It samples four spans of 64 bytes, tries sparse encoding at 205 or more zeros and otherwise tries a palette at 16 or fewer symbols. Levels 8 and 9 can also encode sparse byte differences on one-byte inputs.

For multi-byte elements, a Blosc2LZ payload at most 25% of the input leaves room to try sparse encoding where the plane retry would normally stop. Four windows of 32 elements estimate how many nonzero bytes remain with and without ByteDelta. If at least seven eighths of the bytes would be zero, Adapt2 tries the sparser layout across the concatenated byte planes. Each nonzero is stored as a gap and a value, with a continuation for every 255 zeros. The sparse payload can also be tried when the caller's output buffer was too small for the initial LZ result.

Mode 7 separates gap bytes from values so that similar label transitions can match even when their positions differ. Each stream uses Blosc2LZ only if it shrinks. The six-byte header contains three little-endian uint16 lengths in order, the original gap bytes, the number of values and the stored gap bytes. The rest of the payload after the stored gaps holds the values. A stored length equal to its original length denotes raw bytes.

The plane alternative uses byte shuffle and the adaptive ByteDelta probe even if the first pass selected bitshuffle. Each complete plane with 256 to 16,777,215 bytes gets the same four-window sample. With 2–134 observed symbols and fewer than 220 equal adjacent pairs it tries standalone rANS. Other planes try Blosc2LZ. Either can fall back to raw bytes. The rANS implementation uses four interleaved states, 12-bit probabilities and 16-bit refills. It has no Zstd dependency.

Planes with 224–255 zeros in the sample can also try signed steps. A single byte encodes a gap of up to 126 zeros followed by +1 or −1. A zero token skips 127 zeros. Token 255 introduces a gap byte and another nonzero value. Both sparse formats omit trailing zeros.

## Reproduce the six real inputs

Run in a clean source tree with the Adapt2 changes. The existing input script verifies cached files or downloads the arrays. Use a separate build directory and add `-DDEACTIVATE_ZSTD=ON -DBUILD_PLUGINS=OFF` to test the minimal configuration.

```sh
set -eu
work=$(mktemp -d)
cmake -S . -B "$work/build" -DCMAKE_BUILD_TYPE=Release \
    -DBUILD_TESTS=ON -DBUILD_BENCHMARKS=ON -DBUILD_EXAMPLES=OFF
cmake --build "$work/build" --target bench_adapt1 test_adapt1 test_adapt2 -j8
ctest --test-dir "$work/build" -R '^test_adapt[12]$' --output-on-failure
python3 bench/adapt1/inputs.py "$work/inputs" --fetch
for input in xgc iden miranda qwen gpt2 terrain8; do
    case "$input" in
        xgc|iden|miranda) width=xgc ;;
        qwen|terrain8) width=u16 ;;
        gpt2) width=f32 ;;
    esac
    for seed in 1 2 3; do
        "$work/build/bench/bench_adapt1" "$width" "$work/inputs/$input" 12 "$seed" 8192 adapt2 \
            > "$work/$input-$seed.csv"
    done
done
echo "$work"
```

The harness takes the element width, raw file, threads, trial-order seed, chunk size in KiB and mode. Use `u8` for one-byte data. Mode `adapt2` runs all nine levels. Mode `auto` measures Adapt1 with BloscLZ and LZ4 at levels 1, 5 and 9. The harness warms up both directions and checks decoded bytes. Rates are median decimal GB/s of original data over three encode and five decode passes. Compare the median across seeds per level and input. The CSV's first field identifies the width argument, so keep the input name in the filename.
