# Compare the Adapt1 BloscLZ preview on another CPU

Compare the thread-aware STUNE baseline `469cab21` with its immediate successor on `adapt1-codec`. Both versions use the same stable-bit selector and automatic block sizing. The second version can skip a full bitshuffle when BloscLZ's own probe rejects both ends of a block. This is experimental and affects only automatic, unsplit Adapt1 with BloscLZ below level 9.

## Build both revisions

Run the following from the repository root on Linux or macOS with Git, CMake, a C compiler, Python 3, NumPy and curl. Use the same compiler and flags for both. The commands export the two revisions into a fresh temporary directory. They leave the current checkout alone.

```sh
set -eu
git fetch origin adapt1-codec
base=$(git rev-parse 469cab21)
preview=$(git rev-list --first-parent --reverse "$base..FETCH_HEAD" | head -n 1)
test "$(git rev-parse "$preview^")" = "$base"
work=$(mktemp -d)
echo "$work"
printf '%s\n' "$base" "$preview" > "$work/revisions.txt"
for arm in before after; do
    rev=$base
    if [ "$arm" = after ]; then rev=$preview; fi
    mkdir "$work/$arm"
    git archive "$rev" | tar -xf - -C "$work/$arm"
    cmake -S "$work/$arm" -B "$work/build-$arm" -DCMAKE_BUILD_TYPE=Release \
        -DBUILD_TESTS=ON -DBUILD_BENCHMARKS=ON -DBUILD_EXAMPLES=OFF
    cmake --build "$work/build-$arm" --target bench_adapt1 test_adapt1 \
        test_blosclz_bounds test_blosclz_state test_compress_roundtrip \
        test_getitem test_delta test_blocksize_typesize -j8
    ctest --test-dir "$work/build-$arm" -j6 --output-on-failure \
        -R '^(test_adapt1|test_blosclz_bounds|test_blosclz_state|test_getitem_[0-9].*|test_delta|test_blocksize_typesize|test_compress_roundtrip.*)$'
done
```

## Prepare inputs and run

The default input directory is disposable. To reuse cached raw arrays, set `data` to a directory containing files named `xgc`, `iden`, `miranda`, `qwen`, `gpt2` and `terrain8`. The fetch step checks SHA-256 before reusing them. It requests byte ranges for model weights and downloads about 740 MiB in total on a cold cache. Omit `--fetch` for an offline run. Three 16 MiB synthetic controls are generated locally in either case.

```sh
tools="$work/after/bench/adapt1"
data="$work/inputs"
python3 "$tools/inputs.py" "$data" --fetch
threads=$(nproc 2>/dev/null || sysctl -n hw.logicalcpu)
python3 "$tools/compare.py" "$work/build-before/bench/bench_adapt1" \
    "$work/build-after/bench/bench_adapt1" "$data" \
    --threads 1 12 "$threads" --rounds 6 > "$work/results.csv"
```

Use the available logical CPU count if the machine is restricted by a cpuset. Run on an idle system and record any CPU affinity or frequency settings. A separate pinned P-core run can help interpret 1T results on a hybrid CPU. The script deduplicates thread counts and runs the two executables sequentially, alternating the order each round. It runs every recognized file present, including optional controls from earlier studies. The six main real arrays and the three generated controls yield 54 rows per thread count.

| Input | Data |
|---|---|
| xgc, iden | XGC FP64 potential and ion density |
| miranda | Miranda FP64 density |
| qwen, gpt2 | Qwen2.5-7B BF16 down projection and GPT-2 FP32 token embeddings |
| terrain8 | 2,048 × 2,048 signed 16-bit crop of the SRTM N46E007 tile |
| switch2, switch4, switch8 | Blocks with random outer bits, a compressible head, a compressible tail or a change after the first 128 elements |

The harness uses 8 MiB chunks, automatic blocks, no outer filters and one unsplit stream per block. It warms up each direction, checks decoded bytes and reports median rates over three compression and five decompression passes. The CSV gives the median rate across rounds in decimal GB/s of original data, the median paired percentage change and the number of faster rounds. A positive change is faster. A ratio near 1 on model weights can mean that the gain comes from avoiding unsuccessful compression. The comparison stops on any size, stream-count or layout-tag-count mismatch.

For a single raw array, the first argument selects the element width in `auto` mode. Use `xgc` for 8 bytes, `f32` for 4 or `u16` for 2. The remaining arguments are file, threads, seed, chunk size in KiB and mode.

```sh
"$work/build-after/bench/bench_adapt1" xgc "$data/iden" 12 1 8192 auto
```

## What to send back

Send only `results.csv`, `revisions.txt` and a short `SUMMARY.md`. Include CPU model, physical and logical core counts, OS, compiler and flags, affinity, test results and any missing datasets. Summarize BloscLZ levels 1 and 5 separately by thread count, especially XGC ion density, potential, Miranda, Qwen and GPT-2. Report encode and decode changes, highlight any repeatable losses above 5%, and check BloscLZ level 9 and all LZ4 levels as controls. If a mismatch occurs, include the failing command and diagnostic. Keep datasets, build trees and intermediate logs local.
