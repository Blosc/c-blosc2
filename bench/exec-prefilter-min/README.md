# Opt-in typed prefilter-min experiment

This native-only benchmark compares the existing typed compressed reader with a
disposable compression prefilter that evaluates the **same prepared typed map
kernel** and MiniExpr extrema primitive. Normal builds and dispatch are unchanged.
A compiler-guarded benchmark hook can additionally select this transport behind
the existing public execution boundary for real Python `LazyExpr.compute()` calls.
It adds no public ABI and is not a production execution mode or CI qualification.

The prototype fetches each compressed chunk once, decodes individual blocks using
worker-private single-thread contexts, evaluates into the prefilter's output
workspace, and stores one minimum per physical block. The caller joins the
compression workers and merges these partials in logical block/chunk order.
Only one chunk's partials are retained. The disposable callback returns `1` to
skip filtering/compression; its placeholder chunk is never published.

## Run

Use matching MiniExpr and C-Blosc2 builds. This private experiment needs the
MiniExpr source headers as well as the installed numerical libraries:

```sh
conda run --no-capture-output -n blosc2 cmake \
  -S bench/exec-prefilter-min -B /path/to/external/build \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH=/path/to/numerical/prefix \
  -DMINIEXPR_SOURCE_DIR=/path/to/miniexpr
conda run --no-capture-output -n blosc2 cmake --build /path/to/external/build
conda run --no-capture-output -n blosc2 ctest \
  --test-dir /path/to/external/build --output-on-failure
/path/to/external/build/exec_prefilter_min --benchmark > /path/to/external/timings.jsonl
```

The benchmark uses 16,000,019 float64 values, chunks of 262,144, blocks/tiles of
4,096 and four workers. It runs both interpreter and required-JIT policies, warms
each route, then interleaves seven measurements per route in each of four rounds.
Preparation and input compression are outside the timer. Both routes include
invocation-local context/scratch allocation and cleanup. These are **native C
invocations**, not Python `LazyExpr.compute()` timings; absolute times must not
be compared directly with the earlier Python benchmark.

For prototype-only ASan/UBSan coverage, configure a separate Debug build with
`-DCMAKE_C_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer"`.
Installed codec/core dependencies are not instrumented by that option.

## Contracts and limits

The default CTest checks interpreter/JIT and one/four workers, short/padded
chunks, sNaN-poisoned physical padding, first-NaN payload/order, signed zero,
FP union and caller-environment restoration, input `current_nchunk` preservation,
raise-mask rejection without output publication, and injected callback failure
without replay. Assertions stay enabled in Release. Codec/compression FP flags
are explicitly excluded from numerical reporting.

This is a purpose-built experiment for nonempty, native float64, single-input,
1-D whole-domain `min(x + 1)` and identity `min(x)`. It rejects frame-backed
arrays, masks, initial values and explicit axes. It has no production admission,
scratch-budget, OOM-recovery or general source-callback interface. Allocation
failures abort the benchmark. It is not a replacement for the production
executor's full failure/admission contract or cross-platform qualification.

## Local result (macOS ARM64, Release)

Medians of the four per-round medians:

| Policy | Typed reader | Typed prefilter | Prefilter / reader |
| --- | ---: | ---: | ---: |
| Interpreter | 5.180 ms | 5.591 ms | 1.079x |
| Required JIT | 3.743 ms | 4.098 ms | 1.095x |

Both routes evaluate 3,907 blocks/tiles. The reader decodes 62 complete chunks;
the prototype fetches 62 chunks and performs 3,907 block decodes. Reader-owned
decode/worker buffers total 8.25 MiB (plus metadata); the prototype reports
2.13 MiB of owned buffers/worker metadata, including its scheduling driver,
placeholder and chunk-local partials. **Codec-internal workspaces are excluded
on both sides; this is not a peak-RSS measurement.**

Release and prototype-only ASan/UBSan contract tests both pass. This experiment
does not demonstrate a speed win: the smaller working set trades against
per-block decoder calls and a compression-worker rendezvous per chunk. Those
are plausible overhead sources, not independently profiled attributions.
These standalone results alone do not justify a dispatch decision; the Python
comparison below uses the actual Python-prepared kernel and caller path.

## LazyExpr.compute() comparison

The Python runner also accepts `--size`, `--reduction min|sum`,
`--codec blosclz|lz4|zstd`, and `--filters shuffle|shuffle-bytedelta`.
With `--transport reader`, it leaves normal dispatch untouched and records the
actual route; filter admission and the pairwise-sum preference can select a
production prefilter rather than the typed reader. Filter order and metadata
are included in the JSON output. The experimental typed-prefilter selector
remains restricted to `min`.

Build a separate artifact-off Python wheel with
`CMAKE_ARGS="-DCMAKE_C_FLAGS=-DB2ND_BENCH_PREFILTER_MIN"`, using the same native
source overrides as qualification. For example, with the qualification runner's
three-repository source layout:

```sh
CMAKE_ARGS="-DCMAKE_C_FLAGS=-DB2ND_BENCH_PREFILTER_MIN" \
  conda run --no-capture-output -n blosc2 python \
  /path/to/python-blosc2/scripts/qualify_execution_platform.py \
  --sources /path/to/qualification/sources \
  --work /path/to/external/benchmark-work \
  --results /path/to/external/build-results --phase wheel-off
conda run --no-capture-output -n blosc2 python \
  bench/exec-prefilter-min/compare_lazyexpr.py \
  --candidate /path/to/external/benchmark-work/package-off \
  --legacy /path/to/isolated/legacy-package \
  --results /path/to/external/compute-results --rounds 4
```

`lazyexpr.py` sets `BLOSC2_BENCH_PREFILTER_MIN=1` only in the experimental child
process; unset selects the ordinary reader in that **same wheel**. No Python
dispatch is monkey-patched. Both transports therefore use the same preparation,
specialization, kernel/compiler/FP policies, metadata checks, wrapper and return
path. The ordinary pipeline's report retains the generic typed-storage route
name, so the runner additionally proves the transport with actual counters:
3,907 block decodes / 128 KiB input buffers versus 62 chunk decodes / 8 MiB cache.
The 128 KiB is not the prototype's total scratch; driver/placeholder buffers and
codec-owned workspace still exist. The legacy package is the comparison adapter,
not a released 4.x wheel.

Each child runs the original compressed `min(x + 1)` expression over 16,000,019
float64 values with four workers, chunks 262,144 and blocks 4,096. The timer
surrounds **`expr.compute(jit=..., _getitem=True)`**. Three warmups precede eleven
measurements; four rounds alternate case order and report medians of per-round
medians. Input creation/compression is outside the timer; normal compute dispatch
and execution setup are inside it. Backend counters, scalar result and FP flags
are checked. A wheel without the requested hook fails the transport assertions
rather than silently timing the reader again.

Local macOS ARM64 results:

| Policy | Typed reader | Experimental typed prefilter | Legacy prefilter |
| --- | ---: | ---: | ---: |
| `jit=False` | 8.011 ms | 7.587 ms | 7.623 ms |
| `jit=True` | 9.934 ms | 9.387 ms | 9.585 ms |

Here the typed prefilter is **5.3% / 5.5% faster** than the reader, reversing the
standalone C comparison. These compute-level results supersede any inference
about Python caller performance from the earlier C-only measurements. We have
not isolated all reasons for the absolute timing/kernel-performance differences
between the two harnesses.

The final benchmark wheel passes the ordinary artifact-off migration selection
(`1806 passed, 87 skipped, 584 deselected`) with the experimental selector unset.
Release and prototype-only ASan/UBSan contracts also pass. An existing bundled
Zstd `threading.c.o has no symbols` libtool warning remains in the build log.
The hook deliberately inherits the prototype's narrow admission/OOM/budget
limitations above; the experimental report counts block rather than chunk
decodes. No production default is changed. These are local diagnostics, not
cross-platform or stable-hardware performance acceptance.

## Explaining the C/Python discrepancy (before the core fix)

The original standalone test was **not configuration-equivalent** to Python:
its input used C defaults (BloscLZ, level 5, forward-compatible splitting), its
capture was weak float64 `1.0`, and its math backend was `system`. Python used
Zstd level 1, auto splitting, weak int64 `1`, and `accelerate` on this Mac.

Additional C controls are available:

- `--benchmark-int-capture`: change only `1.0` to an int64 `1`.
- `--benchmark-zstd`: change only input compression to Zstd/1/auto splitting.
- `--benchmark-python-defaults`: match both and request Accelerate, matching
  the observed macOS Python policy (not a portable definition of Python defaults).

Local controls reproduce the reversals **without Python**. With BloscLZ/system,
changing only the capture changes reader interpreter/JIT times from
`5.24 / 3.77 ms` to `5.50 / 7.41 ms`. Thus the JIT reversal is associated with
weak-integer capture handling, not Python dispatch. The generated-code cause and
subsequent fix are recorded below.

Keeping the float capture/system backend but switching compression changes
reader/prefilter interpreter times from `5.24 / 5.66 ms` to `7.39 / 7.08 ms`.
For JIT, they change from `3.77 / 4.05 ms` to `5.66 / 5.57 ms`. Thus input
compression alone reverses the transport ranking. With all observed Python
settings, native C reader interpreter/JIT timings are `7.49 / 9.20 ms`.

Finally, interleaving `LazyExpr.compute()` with its already-prepared native
Cython schedule binding, using the **same kernel, array, tile and worker budget**,
measures `7.880 / 7.797 ms` (interpreter) and `9.886 / 9.790 ms` (JIT):
roughly `0.08–0.10 ms` additional compute-path overhead, not several milliseconds.
A separate 100-call cProfile run likewise puts only about `0.2 ms/call` outside
the native-execution wrapper, including profiler overhead. The large original
C/Python gap must not be labeled Python overhead.

## Weak-integer capture JIT fix

Generated-source inspection identified a missed **vector arithmetic bridge**
admission, not a per-lane cast: the scalar JIT already hoisted the int64-to-float
conversion, but the arithmetic DAG rejected every conversion node. Thus a float
capture used `pj_t->f64_vs[PJ_ARITH_ADD]`, while the equivalent integer capture
selected a scalar loop.

MiniExpr's local `src/dsl_menudet_jit.c` change admits direct uniform
integer-to-float leaves into that bridge. It evaluates the original runtime cast
once after the positive-count guard, without rounding a capture during
preparation. Masked execution and checked/computed conversions keep their existing
lowering. New core API checks cover float32/float64, zero/negative/large captures
through int64 extrema, sNaNs, signed zero, masks, empty blocks, FP parity, TCC/CC,
and generated bridge selection.

Preserved before/after isolated extensions were interleaved over four rounds,
eleven warmed `LazyExpr.compute()` measurements each. JIT reader time fell
`9.916 -> 6.149 ms` (38% less), and typed-prefilter time fell
`9.369 -> 5.675 ms` (39% less). Interpreter timings stayed within the local
roughly 2% variation; interpreter execution is unchanged by this patch.

Rebuilding the legacy adapter with the same updated core and repeating the
three-way compute comparison gives:

| Policy | Typed reader | Experimental typed prefilter | Updated legacy prefilter |
| --- | ---: | ---: | ---: |
| `jit=False` | 7.793 ms | 7.366 ms | 7.749 ms |
| `jit=True` | 6.215 ms | 5.692 ms | 5.861 ms |

The standalone int-capture/BloscLZ control also recovers: JIT reader time falls
from `7.41 ms` to `3.78 ms`, essentially matching the original float-capture
`3.77 ms`. With the observed Python compression/math settings, native C reader
interpreter/JIT timings are `7.37 / 5.71 ms`.

Validation: core Release `434/434`, required-TCC/CC kernel checks `3/3`,
core ASan/UBSan kernel checks `3/3` (generated code and third-party compiler
are not instrumented), artifact-on full-TCC and compact-system-CC parity `2/2`,
isolated artifact-off Python `1806 passed, 87 skipped, 584 deselected`,
and updated legacy cleanup/prefilter selection `23 passed, 16 typed-only skips`.
The bridge-disabled TCC fallback also passes. Existing duplicate `-lm` and bundled
Zstd no-symbol linker warnings remain. The JIT fix and experiment have local
ARM64 evidence, not a new Linux/full-matrix qualification or stable-hardware gate.
The experimental transport remains opt-in; shipping pins/defaults are unchanged.

## Matched BloscLZ C/Python comparison

Use `exec_prefilter_min --benchmark-blosclz-python-policy` for native C, and
`compare_lazyexpr.py ... --codec blosclz` (or `lazyexpr.py ... --codec blosclz`)
for Python. Both use BloscLZ level 5, forward-compatible splitting, shuffle,
the weak int64 `1` capture, strict FP and Accelerate, 16,000,019 float64 values,
chunks 262,144, blocks 4,096 and four workers. The runner records actual codec
settings and compressed byte counts rather than relying on language defaults.

Four rounds alternating C/Python execution order produce the following local
ARM64 medians. Each native invocation interleaves four internal rounds of seven
measurements per transport/policy; Python uses three warmups and eleven timed
`LazyExpr.compute()` calls per case/round. Preparation/input compression is
excluded on both sides. All runs report the same 3,910,991 compressed input bytes.

| Caller / transport | `jit=False` | `jit=True` |
| --- | ---: | ---: |
| C typed reader | 5.515 ms | 3.782 ms |
| Python typed reader | 6.191 ms | 4.169 ms |
| C typed prefilter | 5.988 ms | 4.083 ms |
| Python typed prefilter | 5.986 ms | 4.359 ms |
| Python legacy prefilter | 6.143 ms | 4.354 ms |

For JIT, Python's typed reader is about 0.39 ms / 10% above the native C reader;
the prefilter is slower than the reader on both sides. The comparison still
crosses separately built native libraries and different entry points (internal C
executor versus public facade/binding/compute). Do not assign the entire residual
to Python-language overhead; the matched compression control alone does not
isolate every source of it.

## Cold/warm BloscLZ timings

`lazyexpr.py` now records expression construction, the first `compute()`, and
eleven warmed calls after three initial executions (the first recorded as cold).
`compare_lazyexpr.py`
summarizes both cold and warm times and logical-input GB/s. For native C, launch
`exec_prefilter_min --cold-blosclz reader on` (or `prefilter`, and `off`) in a
fresh process for each cold sample. That mode times plan preparation and
specialization plus first execution, then two more warmups and eleven warmed
measurements.

Cold totals include expression/plan creation and first execution, including JIT
preparation where requested. Top-level imports, input creation/compression and
process launch are excluded. Lazy initialization triggered inside the measured
operations is included. Each process handles only one cold case, so the expression
and in-process JIT caches start fresh; OS file caches are not deliberately flushed.

Eight fresh processes per case, alternating case order, give these medians on the
same ARM64 / BloscLZ-5 / 128,000,152-byte / four-worker workload. Warm numbers
are medians of each process's eleven-call median. Bandwidth uses the logical
uncompressed input size, not compressed bytes or a measured RAM transfer count.

| Caller / transport | JIT | Cold ms | Cold GB/s | Warm ms | Warm GB/s |
| --- | --- | ---: | ---: | ---: | ---: |
| C reader | off | 5.93 | 21.6 | 5.54 | 23.1 |
| C prefilter | off | 5.99 | 21.4 | 5.82 | 22.0 |
| Python reader | off | 10.74 | 11.9 | 5.94 | 21.5 |
| Python typed prefilter | off | 10.75 | 11.9 | 6.01 | 21.3 |
| Python legacy prefilter | off | 9.98 | 12.8 | 6.12 | 20.9 |
| C reader | on | 8.63 | 14.8 | 3.86 | 33.2 |
| C prefilter | on | 8.57 | 14.9 | 3.94 | 32.5 |
| Python reader | on | 14.32 | 8.9 | 4.23 | 30.3 |
| Python typed prefilter | on | 14.23 | 9.0 | 4.34 | 29.5 |
| Python legacy prefilter | on | 13.34 | 9.6 | 4.35 | 29.4 |

Native JIT plan preparation/specialization takes about 4.5 ms, versus about
0.07 ms for interpretation; this is not a compiler-only timing. Python expression
construction itself takes about 3–4 ms on first use, independently of whether
the following compute requests JIT. Those costs were absent from the earlier
warmed-only table. Every cold/warm result and actual backend/transport is checked.
