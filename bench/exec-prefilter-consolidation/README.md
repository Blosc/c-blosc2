# ARM64 prefilter consolidation/deletion experiment

This is a **measurement candidate**, not a completed migration or a request to
remove production features. Normal production dispatch is unchanged.

## Variants and gates

* **A:** pre-candidate production code, with the benchmark-only prototype
  available but unset.
* **B:** extend the existing compressed-output `sink_prefilter` implementation
  with direct contiguous 1-D numeric output and whole-domain float64 min/max.
  `BLOSC2_BENCH_UNIFIED_PREFILTER=1` selects it after metadata-only admission;
  unsupported capabilities retain the reader. Execution errors never replay.
* **C:** an external copy of B with the chunk reader's decode/read/borrow
  functions, execution body and cache fields **physically removed**, not merely
  bypassed. Its old internal execution entry point delegates to the shared
  prefilter and rejects capabilities not yet implemented.
* **Prototype:** benchmark-only direct/split float64 maps and minimum, kept
  separate as a performance reference, not counted as a production replacement.

The shared candidate reuses validation, input decoding, frame access, worker
setup, caches and kernel evaluation from the production compressed sink. A
metadata-only output geometry describes the work; no synthetic compressed array
is created or published. Maps write the final destination directly. Extrema
merge chunk-local block partials in logical order and do not publish the scalar
on failure. General axes, masks, moments, logical partitions and resident
execution are not silently reinterpreted as physical-block reductions.

The deletion gate is feature parity **and** acceptable performance. A smaller C
that rejects valid A requests is not a successful net simplification.

## Reproduction

Use the `blosc2` conda environment. Keep every generated source, package, log,
profiler result, JSON and JUnit file in an external work directory.

Before applying the candidate changes, capture the baseline source (including
the opt-in prototype) as `WORK/source-a` using `materialize.snapshot`, and copy
its isolated, prototype-enabled Python package to `WORK/package-a`. Preserve
that baseline: do not recapture it after adding the candidate.

With an already configured, persistent benchmark wheel build, matching local
MiniExpr, and `B2ND_BENCH_PREFILTER_MIN` compiler define:

```sh
conda run --no-capture-output -n blosc2 python \
  bench/exec-prefilter-consolidation/build.py \
  --repo /path/to/c-blosc2 --python-repo /path/to/python-blosc2 \
  --wheel-build /path/to/persistent/wheel-off --work /path/to/external/WORK
conda run --no-capture-output -n blosc2 python \
  bench/exec-prefilter-consolidation/measure.py \
  --python-repo /path/to/python-blosc2 --work /path/to/external/WORK --phase tests
conda run --no-capture-output -n blosc2 python \
  bench/exec-prefilter-consolidation/measure.py \
  --python-repo /path/to/python-blosc2 --work /path/to/external/WORK \
  --phase benchmark --rounds 5
```

`build.py` materializes B/C, counts physical production-source lines added and
deleted against A, builds isolated extensions, and restores the persistent
wheel's C-Blosc2 source override to the working checkout. It never deletes the
reader from that checkout and does not alter shipping dependency pins.

For native contracts configure this directory with the same installed numerical
prefix and `-DMINIEXPR_SOURCE_DIR=/path/to/miniexpr`. A separate Debug build with
`-DCMAKE_C_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer"` instruments
the shared executor/storage candidate and test fixture, not installed codec
dependencies or generated JIT code.

## What is measured

* `source-metrics.json`: A→B, B→C and A→C added/deleted/net lines for the three
  production C/header files. Tests, benchmark scripts and generated code are
  separate; deleting tests is not counted as a benefit.
* `qualification.json`, JUnit and logs: the full existing execution-migration
  selection plus explicit capability probes for dtype, layout, frame, mixed
  inputs, compressed output, reductions, empty input, FP, alias and budgets.
* `ported-test-assertions.diff`: five accounting expectations ported in an
  **external test copy**: physical tiles, zero-copy identity reduction and static
  worker geometry. Numerical, FP, publication and budget assertions remain.
  No tests are removed/skipped and the user's Python test tree is untouched.
* `benchmark.json`: paired fresh processes over A/B/C and the prototype where
  qualified, JIT off/on, real `LazyExpr.compute()` construction/first/warm times,
  logical-input GB/s, actual route/counters and whole-process peak RSS.
  Kernel/backend/decode counters reject mislabeled transport runs.

Benchmarks use 16,000,019 float64 values per operand, LZ4/5 plus
shuffle/BYTEDELTA, four actual workers, chunks/blocks 262144/4096 for x, and
aligned or offset/smaller-block y layouts. Each process performs three initial
computations and eleven warmed calls, checking full outputs outside timers.
Cold excludes imports and input creation/compression. Peak RSS includes those
operations, NumPy validation and output allocation; it is **not** codec-excluded
scratch or incremental compute RSS. Decode, mapped and gather counters are
reported separately, not blindly summed where ownership overlaps.

The stored-output and sum cases retain their actual production prefilter routes;
they are controls, not claims that the new native candidate implements pairwise
sum. Explicit native capability probes separately test ordered sum and axes.
Prototype capability probing is restricted to its declared subset.

## Initial structural result

B adds 185 net production lines. Removing the reader from B removes another
392 net lines, leaving C **207 lines smaller than A**. That saving is conditional:
C currently lacks supported capabilities. Three large numerical/preparation/
callback/partition modules cannot be counted as reader-only deletion.

The candidate also exposed a prototype admission bug: moments use
`reducer=NONE` internally but have scalar output. The direct-map prototype must
test `plan_info.reduction`, not infer output cardinality from `reducer` alone.
A regression contract now checks rejection without evaluating or writing.

## ARM64 conclusions

The baseline and candidate-with-reader each pass **1,843** migration tests
(87 skipped, 584 deselected). Reader-free C has **77 failures / 1,766 passes**
with the same ported accounting expectations. Explicit probes confirm lost
N-D maps, broadcasting, native ordered sum/axes, truth reductions, variance,
argmin and empty-array support. The smaller build is not feature-equivalent.
Compressed-output native probes still pass, including N-D; the shared candidate
also passes 1-D float32/int32 maps, mixed resident input and frame-backed input.

Five paired fresh-process rounds, eleven warmed calls each, give these JIT
warm medians in milliseconds:

| Compute workload | A | B | C | Prototype |
| --- | ---: | ---: | ---: | ---: |
| `x + 1`, uncompressed | 5.88 | 5.82 | 5.86 | 5.77 |
| `x + y`, aligned | 8.36 | 8.24 | 8.00 | 7.69 |
| `x + y`, offset chunks | 7.66 | 9.09 | 8.77 | 8.05 |
| `x + y`, smaller secondary blocks | 8.02 | 8.93 | 8.90 | 8.18 |
| `min(x + 1)` | 4.63 | 4.70 | 4.81 | 4.70 |
| Production pairwise `sum(x + 1)` | 2.80 | 2.79 | 2.85 | — |
| Production compressed output | 5.23 | 5.25 | 5.22 | — |

Deleting the unused reader does not produce a consistent general speedup:
B/C execution counters match in all 70 paired cases, and paired C/B JIT timing
ratios are near one for most workloads (offset maps have a tentative improvement
whose observed range still includes one). This is not stable-hardware acceptance.
Cold totals and interpreter measurements are retained by the runner; for offset
JIT maps, A/B/C/prototype cold totals are 16.55/17.78/18.11/16.82 ms.

The binary check independently confirms the deletion: `_storage_read`,
`_storage_borrow` and `_storage_decode_chunk` occur in A/B but not C. Extension
file sizes are A=4,786,512, B=4,786,720, C=4,770,096 bytes. C saves about 16 KiB
versus B, not a large library-size reduction.

Peak RSS generally drops when selecting the smaller-working-set transport
(e.g. aligned JIT maps: A/B/C/prototype 828.6/772.8/774.6/766.5 MiB), but there
is no clear additional RSS win from deletion. These are whole-workload peaks,
including large validation arrays, not isolated compute allocations.

**Keep the reader for now, and keep the prototype as a benchmark reference.**
The shared candidate is already competitive for simple maps and min, but the
prototype remains about 9–13% faster than B on the difficult JIT mismatches.
It avoids the shared sink's remaining 128 MB gathering and uses less decode
scratch. Port the proven split/span fast path into the shared implementation,
then close capability gaps before repeating C's deletion gate. Do not add the
prototype as another automatically selected production backend.

Release and ASan/UBSan shared-candidate contracts pass, as do all eight
prototype contracts in each build. Installed codec dependencies and generated
JIT code are not sanitizer-instrumented. Normal dispatch in the final restored
working build still passes the unchanged 1,843-test migration selection.
