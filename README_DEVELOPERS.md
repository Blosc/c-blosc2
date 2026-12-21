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
SLEEF and the TinyCC JIT off by default. Disabling TinyCC does not disable
runtime JIT compilation: the default `AUTO` execution policy (both the
internal `ME_EXEC_AUTO` and the public `B2ND_EXEC_POLICY_AUTO`) still uses
the system C compiler (`cc`) to JIT-compile non-SIMD-eligible kernels into
temporary shared libraries. For strictly interpreter-only execution, for
example on systems without a compiler toolchain or with exec-restricted
temporary directories, explicitly select `ME_EXEC_INTERPRET` or
`B2ND_EXEC_POLICY_INTERPRET`. Windows compute builds require clang-cl. The
optional `sum_linspace` benchmark needs plugins for BYTEDELTA.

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

With compute enabled, `-DBLOSC2_USE_METAL=ON` lets the GPU read Blizz-packed
BF16 weights without expanding the full matrix. After setup, the M4 Pro GPU
delivered 1.4× CPU throughput for one vector and 4.1× for a batch of four in
the [Qwen benchmark](bench/bf16_metal.md). Public matrix APIs still use the CPU.
