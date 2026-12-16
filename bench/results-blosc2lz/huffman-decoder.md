# Choosing the Blosc2LZ Huffman decoder

The selected decoder keeps the [first standalone encoder](huffman.md), including
the initial literal and Huffman coding of sparse signed steps. It builds one
8 KiB table per plane. A lookup can return one, two or three bytes. The same
portable C implementation runs on all three CPUs.

The [paired results](huffman-decoder.csv) include compression ratios, stored
bytes and encode and decode rates for each dataset. The main comparison uses
four variants built against the same library at `291b5044`.

| CSV name | Variant |
|---|---|
| `initial` | First standalone decoder, one or two symbols per lookup |
| `zen_patch` | Independent four-stream implementation with one symbol per lookup and a 4 KiB table |
| `selected` | Direct table construction with up to three symbols per lookup |
| `rans` | Four-state 12-bit rANS from the base revision |

## Results on the six shared arrays

The first four percentage columns compare the selected decoder with the
initial Huffman version. The last two columns change the L9 decode baseline.
Positive values mean higher throughput.

| CPU | Threads | L8 encode | L8 decode | L9 encode | L9 decode | L9 decode vs Zen patch | L9 decode vs rANS |
|---|---:|---:|---:|---:|---:|---:|---:|
| M4 Pro | 1 | 0.0% | +10.0% | −0.1% | +10.4% | +27.4% | +66.3% |
| M4 Pro | 12 | −0.7% | +9.6% | −0.6% | +10.4% | +22.4% | +55.6% |
| Ryzen 7 7800X3D | 1 | −0.2% | +37.0% | −0.4% | +37.5% | +20.8% | +101.1% |
| Ryzen 7 7800X3D | 16 | −0.1% | +15.5% | +0.3% | +16.5% | +3.8% | +59.2% |
| Core i9-13900K | 1 | −0.1% | +20.7% | −0.2% | +20.8% | +23.6% | +111.4% |
| Core i9-13900K | 32 | 0.0% | +3.8% | +0.2% | +4.1% | +0.3% | +23.1% |

The initial and selected versions produced identical compressed sizes within
each paired run. At L9 the median ratio change was +0.10% against the Zen
patch and −0.21% against rANS. The selected encoder is unchanged, so small
encode differences should be interpreted cautiously.

### Full-thread L9 decode

Each cell gives the median rate in GB/s of original data, followed by the
median paired change from the initial Huffman decoder.

| Input | Ratio | M4 Pro 12T | Zen 4 16T | i9-13900K 32T |
|---|---:|---:|---:|---:|
| XGC potential | 1.427× | 53.00 (+9.2%) | 43.92 (+28.3%) | 30.78 (+4.2%) |
| XGC ion density | 1.291× | 47.77 (+11.6%) | 37.51 (+19.5%) | 29.44 (+4.1%) |
| Miranda | 2.411× | 40.46 (+2.0%) | 28.73 (+3.3%) | 31.92 (+0.9%) |
| Qwen | 1.450× | 43.55 (+16.6%) | 25.84 (+23.4%) | 33.65 (+9.7%) |
| GPT-2 | 1.195× | 60.59 (+18.5%) | 27.80 (+13.6%) | 32.58 (+4.0%) |
| Terrain | 2.987× | 27.96 (−5.4%) | 25.00 (+5.2%) | 49.97 (+1.7%) |

The 8 MiB terrain tile is a single chunk. On the M4 Pro, a further 20 pairs
at 12 threads gave +0.7%, but eight pairs at one thread still gave −5.9%.
The selected decoder trailed the Zen patch by about 10% on terrain at full
thread count on both x86 hosts, with a higher ratio (2.987× vs 2.948×).

Across 25 real inputs on the M4 Pro at 12 threads, median L9 encode changed
by −0.3% and decode by +4.3%. At L8 the changes were −0.1% and +0.4%.
Many of those inputs bypass Huffman coding at L8. A separate 164-input
round-trip check at both levels matched the initial sizes in all 328 cases.

## Why these choices

* Long codes seldom leave room for a second symbol in the 11-bit window.
  At 6 or more bits per original byte the decoder uses a fixed one-byte
  output stride. If the longest code is at most five bits and pairs are
  enabled, every lookup emits exactly two bytes. XGC benefits from both.
* For mixed code lengths the table stores the longest sequence that fits.
  It considers triples below an estimated 3.5 bits per symbol. This helps
  Qwen and GPT-2. The tail keeps decoding several symbols when space allows,
  which matters when one of the four streams finishes early.
* Reducing the maximum code length to ten bits cost 1.27% in terrain ratio
  and 1.93% on the 50 µm image. Reading streams backwards added encoding
  work in the prototype. Neither change justified a new byte layout.
* Switching to single-symbol decoding at four or five bits improved
  full-thread terrain performance on x86, but made the one-thread loss on
  the M4 Pro worse. The optional SSE2 bit-plane probe helped some Zen 4
  single-thread L1 and L4 encodes. Its full-thread and Intel results were
  mixed. It is independent of Huffman decoding and was left out.

In a separate six-pair check against Blosc2LZ using Zstd's internal Huffman
routines, the selected implementation changed L9 decode by +9.2% on the M4
Pro, −6.3% on Zen 4 and −0.5% on Intel at full concurrency. The reference
enabled BMI2 on x86. This comparison includes differences in plane handling.
The `ref_selected_*` columns give the selected rates from that separate run.

## Measurement method

Use the [benchmark inputs and setup](../blosc2lz.md) with 8 MiB chunks,
automatic 128 KiB full-chunk blocks, no outer filters and levels 8 and 9.
The six real inputs above use eight paired trials at full concurrency and
four at one thread. The x86 single-thread runs used CPU 0. The extra Apple
inputs use six full-thread trials with only the initial and selected versions.
Blank CSV cells indicate comparisons that were not run.

Each trial rotates the order of the variants every two seeds and reverses it
on alternate seeds. Each run warms up, measures three encode and five decode
passes, takes the median for each direction and checks decoded bytes. The
`vs_*` columns are median percentage changes within matched trials. The
summary takes the median across the six inputs, giving each equal weight.
The compilers were Apple Clang 21.0.0, GCC 16.2.1 on Zen 4 and GCC 15.2.0
on Intel.

## Fixed and variable output loops

The [paired follow-up](huffman-loops.csv) compares `selected` (09d464f3) with
`optimized`, which uses a shared offset for fixed output, separate pointers
for variable output, cached symbol lengths and runtime BMI2 dispatch on x86-64.
The table shows median throughput changes across the same six real inputs,
using four pairs at one thread and six at full concurrency. Stored sizes
matched in every pair. The CSV also includes the synthetic `switch2` control
at full concurrency. Rates are in GB/s and `dec_wins` counts faster decodes.

| CPU | Threads | L8 encode | L8 decode | L9 encode | L9 decode |
|---|---:|---:|---:|---:|---:|
| M4 Pro | 1 | −0.4% | +0.2% | +0.2% | +7.3% |
| M4 Pro | 12 | +0.1% | +2.5% | +0.3% | +1.8% |
| Zen 4 | 1 | +1.2% | +0.3% | +1.5% | +5.0% |
| Zen 4 | 16 | +1.7% | +0.3% | +2.2% | +2.5% |
| i9-13900K | 1 | +3.2% | +5.6% | +3.8% | +6.2% |
| i9-13900K | 32 | +0.7% | −0.2% | +1.5% | +0.5% |
