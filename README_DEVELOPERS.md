# Developer notes

## Optional B2ND compute engine

A standalone build provides compression, storage, array I/O, constant fills
and byte repetition. It does not need MiniExpr or link Accelerate. The
`BUILD_LITE` codec selection is independent of the compute option.

Enable numerical constructors, expressions, reductions, random sampling,
grouped operations and matrix products with one CMake option.

```sh
cmake -S . -B build-compute -DCMAKE_BUILD_TYPE=Release -DBLOSC2_BUILD_COMPUTE=ON
cmake --build build-compute -j8
ctest --test-dir build-compute -R '^test_b2nd_' --output-on-failure
```

Compute requires MiniExpr. The bundled build fetches a pinned core with
SLEEF and the TinyCC JIT off by default. Windows compute builds require
clang-cl. The optional `sum_linspace` benchmark needs plugins for BYTEDELTA.

- Set `BLOSC2_MINIEXPR_ROOT` to an installation prefix or a source tree with
  a prebuilt library under `build/`. For a relocatable static installation,
  use the MiniExpr CMake package.
- With `BLOSC_DEPENDENCY_MODE=EXTERNAL`, supply the installed MiniExpr package
  on the CMake search path. `AUTO` looks for the package before fetching.
- A parent project can supply `miniexpr::core` before adding C-Blosc2.
  Python-Blosc2 requests this using `BLOSC2_USE_PARENT_MINIEXPR=ON`.
  Install the parent core with `MINIEXPR_INSTALL_CORE=ON` when exporting
  static targets. Do not mix a parent core with `BLOSC2_MINIEXPR_ROOT`.

For compatibility, requesting a parent core or setting a MiniExpr root
enables compute on a fresh configuration. An explicit
`-DBLOSC2_BUILD_COMPUTE=OFF` takes precedence.

Installed clients can request `find_package(Blosc2 CONFIG REQUIRED COMPONENTS COMPUTE)`.
In C, include `b2nd.h` and check `#if BLOSC2_HAVE_COMPUTE` for the numerical
APIs. The portable `b2nd_exec.h` interface remains available in both builds.
Use `b2nd_exec_available()` to check the linked library at runtime.

## Experimental BF16 projections on Apple silicon

The private Metal path is opt-in. The public matrix APIs still select the
CPU. The extra build links the system Metal and Foundation frameworks and
embeds the shader source. The first projection compiles it on the device.

```sh
cmake -S . -B build-metal -DCMAKE_BUILD_TYPE=Release \
  -DBLOSC2_BUILD_COMPUTE=ON -DBLOSC2_USE_METAL=ON
cmake --build build-metal -j8 --target test_b2nd_metal bench_bf16_metal
ctest --test-dir build-metal -R '^test_b2nd_metal$' --output-on-failure
build-metal/bench/bench_bf16_metal /path/to/qwen.bf16 18944 6 > trials.csv
```

The test skips when the process has no supported GPU. The benchmark requires
hardware execution. Use the 3,584 × 18,944 BF16 tensor pinned as `qwen` in
[the input recipe](bench/blizz/inputs.py). The two numbers select the first
K columns of every row and the trial count. The CSV records per-trial medians
for `W @ x` and `X @ W.T`. CPU controls use level-zero and Blizz B2ND arrays.
Metal uses contiguous raw weights or the packed Blizz frame. Wall time includes
input staging, submission, completion and output copying. Standard error shows
device setup, snapshot sizes, preparation and first-call latency separately.

[`b2nd_metal_prepare`](blosc/b2nd-metal.h) copies the weights once into shared
storage. It accepts full BF16 rows with K divisible by eight and a single
buffer below 4 GiB. Packed weights need a resident contiguous frame with
full-width blocks, all using Blizz's packed BF16 representation. A return of
1 leaves the original matrix available for ordinary CPU execution.

Reuse the snapshot for synchronous `b2nd_metal_project` calls. Eligible
batches of 1, 2, 4 or 8 contiguous BF16 vectors produce contiguous FP32
output. Other requests use the existing CPU path when possible. Check
`used_metal` in the private report. Propagate negative errors. Call
`b2nd_metal_free` after the last concurrent request finishes.
