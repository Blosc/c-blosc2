# Four-stream Huffman in Blosc2LZ

The [per-input results](huffman.csv) compare the four-state rANS implementation
at `291b5044`, the standalone Huffman candidate, and an experimental build
calling Zstd 1.6.0's internal four-stream Huffman routines. The latter uses
the same plane selector as the baseline. The standalone candidate can also
Huffman-code signed steps and stores the first byte literally. These are
end-to-end Blosc2LZ measurements, including filters, retries and raw planes.

## Six shared arrays

These are median percentage changes from rANS across XGC potential and ion
density, Miranda, Qwen, GPT-2 and terrain. Positive values indicate faster
throughput or a higher compression ratio.

| CPU | Threads | L8 encode | L8 decode | L9 encode | L9 decode |
|---|---:|---:|---:|---:|---:|
| Apple M4 Pro | 1 | +12.0% | +48.3% | +13.7% | +60.9% |
| Apple M4 Pro | 12 | +13.7% | +40.2% | +14.4% | +50.6% |
| Ryzen 7 7800X3D | 1 | +22.0% | +41.9% | +24.1% | +63.0% |
| Ryzen 7 7800X3D | 16 | +19.0% | +23.2% | +24.8% | +33.3% |
| Core i9-13900K | 1 | +11.1% | +55.1% | +12.8% | +79.4% |
| Core i9-13900K | 32 | +7.0% | +11.7% | +11.1% | +18.5% |

Median ratio changes were −0.11% at L8 and −0.21% at L9. Compared with
Zstd's Huffman routines, full-thread L9 decode was 2.2% slower on the M4 Pro,
27.6% slower on Zen 4 and 4.4% slower on Intel. The x86 reference enabled
BMI2 on both hosts. The standalone implementation used portable C.

## Where the tradeoff changes

Across 25 real inputs at 12 threads on M4 Pro, L9 gained 12.1% on encode
and 55.1% on decode, with a median ratio change of −0.08%. The two ratio
losses over 1% were Isabel cloud (−1.47%) and EXAFEL raw (−1.01%).
At L8, 16 inputs stored no entropy-coded planes in either build and median
decode improved only 0.6%. Allen labels at 50 µm used neither entropy
coder. Its L9 decode change was −6.2% initially and −2.4% over 16 more pairs.

In a separate check of 164 real and synthetic inputs at both levels, 10 of
328 ratios fell by more than 1%, all at L9. The largest loss was on eight
byte planes with isolated signed unit changes about once per eight samples.
The ratio fell from 11.67× to 11.03×. Direct Huffman alone reached 7.20×.
Encoding the gaps before Huffman recovered most of the difference. Over
16 alternating pairs, throughput rose from 3.54 to 4.71 GB/s on encode
and from 9.75 to 30.12 GB/s on decode.

## Method

Use the [benchmark guide](../blosc2lz.md) with no outer filters, 8 MiB
chunks, automatic 128 KiB full-chunk blocks and the same raw inputs in
each build. Test levels 8 and 9 with seeds 6–11 at full thread count and
6–9 at one thread. Alternate the order of the three variants on successive
seeds. The x86 single-thread runs used CPU 0. The host compilers were
Apple Clang 21.0.0, GCC 16.2.1 on Zen 4 and GCC 15.2.0 on Intel.

CSV rates are medians in decimal GB/s of original data. Each run takes the
median of three compression passes and five decompression passes after
warm-up and checks decoded bytes. The `vs_*` columns are median paired
percentage changes, which can differ from the change between the displayed
rates. The `*_share` columns count the percentage of original bytes in
planes stored using entropy coding, including Huffman-coded signed steps.
They exclude discarded attempts.
