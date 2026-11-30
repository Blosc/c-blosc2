"""Time real LazyExpr.compute() calls against isolated comparison packages.

The prefilter transport requires a benchmark-only wheel built with
CMAKE_ARGS=-DCMAKE_C_FLAGS=-DB2ND_BENCH_PREFILTER_MIN.
"""

import argparse
import json
import os
import resource
import statistics
import sys
import sysconfig
import time
from pathlib import Path

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--package", type=Path, required=True)
parser.add_argument("--transport", choices=("reader", "prefilter", "legacy", "unified"), required=True)
parser.add_argument("--jit", choices=("on", "off"), required=True)
parser.add_argument("--repeat", type=int, default=11)
parser.add_argument("--size", type=int, default=16_000_019)
parser.add_argument("--reduction", choices=("min", "sum", "map", "stored"), default="min")
parser.add_argument("--workers", type=int, choices=(1, 4), default=4)
parser.add_argument("--require-native", action="store_true")
parser.add_argument(
    "--second-layout", choices=("none", "aligned", "chunk", "offset", "blocks"), default="none"
)
parser.add_argument("--secondary-cache", choices=("on", "off"), default="on")
parser.add_argument("--secondary-mode", choices=("gather", "split"), default="gather")
parser.add_argument("--driver", choices=("dynamic", "static"), default="dynamic")
parser.add_argument("--filters", choices=("shuffle", "shuffle-bytedelta"), default="shuffle")
parser.add_argument("--codec", choices=("zstd", "blosclz", "lz4"), default="zstd")
args = parser.parse_args()
if args.second_layout != "none" and args.reduction != "map":
    parser.error("a second input requires --reduction=map")
if args.reduction == "sum" and args.transport not in ("reader", "unified"):
    parser.error("--reduction=sum requires --transport=reader")
if args.repeat < 1:
    parser.error("--repeat must be positive")
if args.size < 1:
    parser.error("--size must be positive")
args.package = args.package.resolve()
sys.path[:0] = [str(args.package), sysconfig.get_path("purelib"), sysconfig.get_path("platlib")]
if args.transport == "prefilter":
    os.environ["BLOSC2_BENCH_PREFILTER_MIN"] = "1"
else:
    os.environ.pop("BLOSC2_BENCH_PREFILTER_MIN", None)
if args.transport == "unified":
    os.environ["BLOSC2_BENCH_UNIFIED_PREFILTER"] = "1"
else:
    os.environ.pop("BLOSC2_BENCH_UNIFIED_PREFILTER", None)
os.environ["BLOSC2_BENCH_SECONDARY_CACHE"] = "1" if args.secondary_cache == "on" else "0"
os.environ["BLOSC2_BENCH_SECONDARY_MODE"] = args.secondary_mode
os.environ["BLOSC2_BENCH_PREFILTER_DRIVER"] = args.driver

# Dependency paths must be selected before importing the isolated package.
import blosc2
import numpy as np

assert Path(blosc2.__file__).is_relative_to(args.package)
assert Path(blosc2.blosc2_ext.__file__).is_relative_to(args.package)
blosc2.set_nthreads(args.workers)
compression = (
    {
        "codec": blosc2.Codec.BLOSCLZ if args.codec == "blosclz" else blosc2.Codec.LZ4,
        "clevel": 5,
        "splitmode": blosc2.SplitMode.FORWARD_COMPAT_SPLIT,
    }
    if args.codec in {"blosclz", "lz4"}
    else {"codec": blosc2.Codec.ZSTD, "clevel": 1, "splitmode": blosc2.SplitMode.AUTO_SPLIT}
)
compression["filters"] = [blosc2.Filter.SHUFFLE]
if args.filters == "shuffle-bytedelta":
    compression["filters"].append(blosc2.Filter.BYTEDELTA)
array = blosc2.asarray(
    np.arange(args.size, dtype=np.float64), chunks=(262144,), blocks=(4096,), cparams=compression
)
logical_bytes = array.size * array.dtype.itemsize
operands = {"x": array}
second_layouts = {
    "aligned": (262144, 4096),
    "chunk": (131072, 4096),
    "offset": (131089, 4096),
    "blocks": (131089, 2048),
}
second = None
if args.second_layout != "none":
    chunk2, block2 = second_layouts[args.second_layout]
    second = blosc2.asarray(
        np.arange(args.size, dtype=np.float64) * 0.5 - 3,
        chunks=(chunk2,),
        blocks=(block2,),
        cparams=compression,
    )
    operands["y"] = second
    logical_bytes *= 2
start = time.perf_counter_ns()
source = "x + 1" if args.reduction in ("map", "stored") else f"{args.reduction}(x + 1)"
if second is not None:
    source = "x + y"
expr = blosc2.lazyexpr(source, operands)
setup_ms = (time.perf_counter_ns() - start) / 1e6
jit = args.jit == "on"
expected = 1.0 if args.reduction == "min" else args.size * (args.size + 1) / 2
if args.reduction in ("map", "stored"):
    expected = (
        np.arange(args.size, dtype=np.float64) * 1.5 - 3
        if second is not None
        else (np.arange(args.size, dtype=np.float64) + 1)
    )


def check(value):
    if args.reduction in ("map", "stored"):
        if args.reduction == "stored":
            value = value[:]
        np.testing.assert_array_equal(value, expected)
    else:
        assert value == expected


def execute():
    options = {"_require_native": True, "parallel_reductions": True} if args.require_native else {}
    return expr.compute(jit=jit, _getitem=args.reduction != "stored", **options)


start = time.perf_counter_ns()
value = execute()
cold_compute_ms = (time.perf_counter_ns() - start) / 1e6
check(value)
cold_report = dict(expr._native_execution_report)
for _ in range(2):
    check(execute())
samples = []
for _ in range(args.repeat):
    start = time.perf_counter_ns()
    value = execute()
    samples.append((time.perf_counter_ns() - start) / 1e6)
    check(value)
report = expr._native_execution_report
if args.reduction == "map" and args.size >= 16_000_000:
    assert report["requested_workers"] == args.workers, report
assert report["backend"] == ("menudet-jit" if jit else "menudet-interpreter")
assert report["fp_flags"] == 0
assert cold_report["backend"] == report["backend"]
assert cold_report["route"] == report["route"]
assert cold_report["fp_flags"] == 0
if args.reduction == "stored":
    assert report["route"] == "menudet-prefilter", report
elif args.transport == "legacy":
    assert report["route"] == "parallel-prefilter-reduction"
elif report["route"] in {"parallel-prefilter-pairwise-sum", "parallel-prefilter-reduction"}:
    # Record normal dispatch on either side of the input-admission and
    # pairwise-sum preference changes; never force a favorable transport.
    expected_route = (
        "parallel-prefilter-pairwise-sum" if args.reduction == "sum" else "parallel-prefilter-reduction"
    )
    assert report["route"] == expected_route, report
    assert report["input_materialization_bytes"] == 0
else:
    assert report["route"] == "c-blosc2-typed-storage", report
    if args.reduction == "map":
        assert report["output_copy_bytes"] == 0
        assert report["input_materialization_bytes"] == 0
    nblocks = (args.size + 4095) // 4096
    calls = nblocks
    if args.transport == "prefilter" and second is not None and args.secondary_mode == "split":
        cuts = set(range(0, args.size, 4096))
        for origin in range(0, args.size, chunk2):
            cuts.update(range(origin, min(origin + chunk2, args.size), block2))
        calls = len(cuts)
        assert report["gather_bytes"] == report["gathered_bytes"] == 0
    assert report["jit_calls"] == (calls if jit else 0), report
    assert report["interpreter_calls"] == (0 if jit else calls), report
    assert report["map_calls"] == calls, report
    if args.transport == "prefilter":
        # The API's generic typed-storage route name does not distinguish this
        # compile-time experiment. Prove the requested transport actually ran:
        # block decodes and block-sized buffers, not the reader's chunk cache.
        assert report["decodes"] == nblocks if second is None else report["decodes"] > nblocks
        assert (
            report["decode_bytes"]
            == report["requested_workers"] * (4096 + (block2 if second is not None else 0)) * 8
        ), report
    elif args.transport == "unified":
        assert report["decodes"] >= nblocks
    else:
        if second is None:
            assert report["decodes"] == (args.size + 262143) // 262144
        else:
            assert report["decodes"] >= array.schunk.nchunks + second.schunk.nchunks, report
        if args.reduction == "min":
            assert report["decode_bytes"] == report["requested_workers"] * 262144 * 8
print(
    json.dumps(
        {
            "transport": args.transport,
            "reduction": args.reduction,
            "jit": jit,
            "workers": args.workers,
            "require_native": args.require_native,
            "expression": source,
            "second_layout": args.second_layout,
            "secondary_cache": args.secondary_cache,
            "secondary_mode": args.secondary_mode,
            "driver": args.driver,
            "input_layouts": [
                {"chunks": value.chunks, "blocks": value.blocks} for value in operands.values()
            ],
            "codec": array.cparams.codec.name,
            "clevel": array.cparams.clevel,
            "splitmode": array.cparams.splitmode.name,
            "filters": [value.name for value in array.cparams.filters],
            "filters_meta": array.cparams.filters_meta,
            "input_compressed_bytes": sum(value.schunk.cbytes for value in operands.values()),
            "logical_input_bytes": logical_bytes,
            "package": str(args.package),
            "extension": blosc2.blosc2_ext.__file__,
            "median_ms": statistics.median(samples),
            "setup_ms": setup_ms,
            "cold_compute_ms": cold_compute_ms,
            "cold_total_ms": setup_ms + cold_compute_ms,
            "cold_gbps": logical_bytes / (setup_ms + cold_compute_ms) / 1e6,
            "warm_gbps": logical_bytes / statistics.median(samples) / 1e6,
            "peak_rss_bytes": resource.getrusage(resource.RUSAGE_SELF).ru_maxrss
            * (1 if sys.platform == "darwin" else 1024),
            "samples_ms": samples,
            "cold_report": cold_report,
            "report": report,
        }
    )
)
