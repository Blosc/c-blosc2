# Adapt2 on the M4 Pro, Zen 4 and Raptor Lake

The best balance came from keeping the four-histogram encoder and choosing the decoder's table width at compile time. The x86-64 build uses a 16 KiB table and tests the updated state for refill. The M4 Pro keeps a 32 KiB table that supplies the refill threshold before the multiply finishes. Both consume a 64-bit load one 16-bit word at a time in lane order.

All 648 runs of the standard benchmark produced the same byte counts, block sizes and tag counts as their corresponding control runs. The test comparing logical block payloads to the original codec also passed. The wire format did not change.

## Measuring the effect

Each percentage is the median of the six real datasets' percentage changes. Each dataset contributes equally regardless of its byte count. The first two columns of gains compare the final version to the original Adapt2 implementation. The last column isolates the new decoder against the previously optimized version.

| CPU | Threads | Level | Encode vs original | Decode vs original | Decode vs previous |
|---|---:|---:|---:|---:|---:|
| M4 Pro | 1 | 8 | +74.6% | +106.5% | +0.7% |
| M4 Pro | 1 | 9 | +82.1% | +116.7% | +0.9% |
| M4 Pro | 12 | 8 | +61.4% | +99.0% | -0.2% |
| M4 Pro | 12 | 9 | +69.9% | +109.2% | +0.4% |
| Ryzen 7 7800X3D | 1 | 8 | +32.9% | +55.9% | +8.4% |
| Ryzen 7 7800X3D | 1 | 9 | +34.6% | +61.1% | +8.6% |
| Ryzen 7 7800X3D | 12 | 8 | +23.1% | +42.8% | +9.5% |
| Ryzen 7 7800X3D | 12 | 9 | +25.6% | +45.8% | +9.3% |
| Ryzen 7 7800X3D | 16 | 8 | +14.4% | +34.8% | +21.5% |
| Ryzen 7 7800X3D | 16 | 9 | +16.7% | +40.0% | +23.8% |
| Core i9-13900K | 1 | 8 | +38.9% | +33.9% | +12.7% |
| Core i9-13900K | 1 | 9 | +43.4% | +38.6% | +13.5% |
| Core i9-13900K | 12 | 8 | +27.9% | +24.6% | +8.8% |
| Core i9-13900K | 12 | 9 | +35.3% | +33.9% | +12.0% |
| Core i9-13900K | 32 | 8 | +18.8% | +10.7% | +8.4% |
| Core i9-13900K | 32 | 9 | +28.4% | +17.8% | +10.2% |

At level 9 on each x86 host, the final decoder won all 30 one-thread and all 42 paired rounds at each multithread setting. Recompiling the codec objects with Clang confirmed the gains. The median improvement over the previous decoder was 12.2% at one thread and 17.1% at 16 threads for Zen 4, and 9.7% at one thread and 7.6% at 32 threads for Intel.

The M4 Pro result is close to even. A longer 12-thread run with two copies of each implementation measured −1.9% on XGC potential and −1.2% on GPT-2 when pooling copies. Terrain is a single 8 MiB chunk and its timing is sensitive to small changes. Even two identical copies of the previous decoder differed by 9% there. Treat the terrain speedup with caution.

## Full-thread throughput

Each cell gives encode / decode in decimal GB/s of uncompressed input. Ratios use the 12-thread size common to the three hosts. At 16 or 32 threads, automatic sizing can choose smaller blocks for a short final chunk. The CSV includes exact sizes for every thread count.

### Level 8

| Dataset | Ratio | M4 Pro 12T | Zen 4 16T | Intel 32T |
|---|---:|---:|---:|---:|
| XGC potential | 1.427× | 15.46 / 34.33 | 13.17 / 26.39 | 19.17 / 26.41 |
| XGC ion density | 1.292× | 13.24 / 32.45 | 10.69 / 25.61 | 16.79 / 26.03 |
| Miranda | 2.371× | 21.24 / 39.18 | 18.07 / 27.80 | 27.77 / 31.34 |
| Qwen | 1.453× | 9.23 / 18.46 | 7.09 / 12.38 | 14.83 / 20.25 |
| GPT-2 | 1.198× | 12.76 / 30.68 | 9.49 / 18.43 | 16.91 / 25.54 |
| Terrain | 1.937× | 12.93 / 32.51 | 14.21 / 42.16 | 24.19 / 60.69 |

### Level 9

| Dataset | Ratio | M4 Pro 12T | Zen 4 16T | Intel 32T |
|---|---:|---:|---:|---:|
| XGC potential | 1.427× | 15.23 / 34.46 | 13.17 / 26.67 | 19.07 / 26.40 |
| XGC ion density | 1.294× | 12.88 / 31.34 | 10.24 / 24.46 | 15.71 / 25.10 |
| Miranda | 2.392× | 11.05 / 32.84 | 9.22 / 24.50 | 16.71 / 29.26 |
| Qwen | 1.453× | 9.24 / 18.39 | 7.08 / 12.43 | 14.85 / 20.15 |
| GPT-2 | 1.198× | 12.78 / 30.27 | 9.51 / 18.02 | 16.57 / 25.48 |
| Terrain | 2.679× | 6.18 / 15.86 | 5.41 / 12.01 | 12.46 / 24.08 |

Level 8 is the better starting point for these arrays. Level 9 leaves Qwen and GPT-2 sizes unchanged, barely improves XGC, and improves the Miranda ratio by 0.9% at a substantial encode cost. Terrain gains 38.3% in ratio at level 9. Its decode throughput falls by 51–72% compared with level 8.

## Method and checks

- The original implementation was `e6d34ac5`. The previous version was `864eb2b9`, which includes the four-state decoder in `3f7fb36c` and the optimized encoder. The final version was `32a94663`. The intervening `fc4cee38` fixes a Windows macro collision.
- Release builds used Apple Clang 21 on the Mac, GCC 16.2 on the Ryzen 7 7800X3D, and GCC 15.2 on the Core i9-13900K. One-thread Linux measurements ran on CPU 0. All other runs were unpinned. The Clang check used Clang 23 on AMD and 21 on Intel for the codec objects only.
- Runs use 8 MiB chunks, automatic 128 KiB full-chunk blocks, no outer filters and no splitting. Inputs came from `bench/adapt1/inputs.py` and were checked against its SHA-256 values. The level grid includes the three synthetic switch controls. These controls are excluded from the six-dataset medians.
- [levels.csv](levels.csv) contains the final standard benchmark, with a warmup then the median of three encode and five decode passes. [platforms.csv](platforms.csv) contains the paired results for levels 8 and 9. Its speed comparisons are factors, so 1.10 means 10% faster. The previous decoder is labeled `published` there.
- The paired runner links three revisions of `adapt2.c` into one program. Each round varies execution order. Each rate is the median of five rounds at one thread and seven rounds at higher counts. Multithread rounds take the median of three passes. The runner compares encoded headers and payloads in logical block order and checks decoded bytes against the original input. Timing excludes these checks.
- For one thread, the concatenated level 8 and 9 compressed chunks from all six inputs yielded the same SHA-256 digest on all three platforms, `98c275ea9136a7e3aaa843b21fabc89711e0104bd629f6b0026d9ec204967e16`.
- The sweep also tried eight histograms, a variable shift in the encoder, a smaller table on all architectures, and several refill strategies. Eight histograms helped Zen 4 by about 2% at level 9 but failed to deliver consistent gains elsewhere. A uniform 16 KiB table with the shifting loop cost the M4 Pro about 3% at one thread in the four-input screen. These are measurements on three machines, with no attempt to infer results for untested CPU families.

## Earlier measurements

The [initial M4 Pro sweep](summary.csv) covers 60 inputs before the rANS optimizations. The [decoder](rans-decode.csv) and [encoder](rans-encode.csv) comparisons measure those optimizations separately. Use [levels.csv](levels.csv) for the final level 1–9 rates.

## Reproducing the runs

Extract [the replay archive](platform-evidence.tar.gz) into a temporary directory. Set `repo` to an absolute path to the Git checkout with the three revisions. Run the following in the temporary directory using Bash, CMake, GCC or Clang, Python with NumPy, and curl. Set `native` to the logical thread count. The example uses 16 on Linux. On the Mac use 12. The helper links against the default bundled dependencies.

```bash
mkdir src
git -C "$repo" archive 32a94663 | tar -xf - -C src
git -C "$repo" show e6d34ac5:blosc/adapt2.c > stock.c
git -C "$repo" show 864eb2b9:blosc/adapt2.c > head.c
cp src/blosc/adapt2.c chosen.c
python3 src/bench/adapt1/inputs.py inputs --fetch
cmake -S src -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTS=ON -DBUILD_BENCHMARKS=ON -DBUILD_EXAMPLES=OFF
cmake --build build --parallel 8
ln -s build/_deps deps
native=16
bash pair-run.sh "$native"
bash official.sh "$native" > grid.csv
```

The archive includes the timing rows for the paired tests in `measurements/`. The columns are dataset, level, threads, operation, variant, round, input bytes, stored bytes, first block bytes and GB/s. The names `stock`, `head` and `chosen` correspond to the three revisions above. The archive excludes the input arrays, build products and source trees.
