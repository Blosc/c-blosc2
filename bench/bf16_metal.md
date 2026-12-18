# Experimental BF16 projections on Apple silicon

The private Metal path is opt-in. The public matrix APIs still select the
CPU. The extra build links the system Metal and Foundation frameworks and
embeds the shader source. The first projection compiles it on the device.

Run the [benchmark](bench_bf16_metal.c) from the repository root. Replace
`/path/to/qwen.bf16` with the Qwen2.5-7B down projection described below.

```sh
cmake -S . -B build-metal -DCMAKE_BUILD_TYPE=Release \
  -DBLOSC2_BUILD_COMPUTE=ON -DBLOSC2_USE_METAL=ON
cmake --build build-metal -j8 --target test_b2nd_metal bench_bf16_metal
ctest --test-dir build-metal -R '^test_b2nd_metal$' --output-on-failure
build-metal/bench/bench_bf16_metal /path/to/qwen.bf16 18944 6 > trials.csv
```

The test skips when the process has no supported GPU. The benchmark requires
hardware execution. Use the 3,584 × 18,944 BF16 tensor pinned as `qwen` in
[the input recipe](blizz/inputs.py). The example uses all 18,944 columns
and six trials. For smaller widths the benchmark takes the first K columns
of each row.

The CSV records per-trial medians for `W @ x` and `X @ W.T`. CPU controls
use level-zero and Blizz B2ND arrays.
Metal uses contiguous raw weights or the packed Blizz frame. Wall time includes
input staging, submission, completion and output copying. Standard error shows
device setup, snapshot sizes, preparation and first-call latency separately.

## Reusing weights

[`b2nd_metal_prepare`](../blosc/b2nd-metal.h) copies the weights once into shared
storage. It accepts full BF16 rows with K divisible by eight and a single
buffer below 4 GiB. Packed weights need a resident contiguous frame with
full-width blocks, all using Blizz's packed BF16 representation. A return of
1 leaves the original matrix available for ordinary CPU execution.

Reuse the snapshot for synchronous `b2nd_metal_project` calls. Eligible
batches of 1, 2, 4 or 8 contiguous BF16 vectors produce contiguous FP32
output. Other requests use the existing CPU path when possible. Check
`used_metal` in the private report. Propagate negative errors. Call
`b2nd_metal_free` after the last concurrent request finishes.
