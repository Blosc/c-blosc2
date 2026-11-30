"""Time real LazyExpr.compute() calls against isolated comparison packages.

The prefilter transport requires a benchmark-only wheel built with
CMAKE_ARGS=-DCMAKE_C_FLAGS=-DB2ND_BENCH_PREFILTER_MIN.
"""

import argparse
import json
import os
import statistics
import sys
import sysconfig
import time
from pathlib import Path

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--package", type=Path, required=True)
parser.add_argument("--transport", choices=("reader", "prefilter", "legacy"), required=True)
parser.add_argument("--jit", choices=("on", "off"), required=True)
parser.add_argument("--repeat", type=int, default=11)
parser.add_argument("--size", type=int, default=16_000_019)
parser.add_argument("--reduction", choices=("min", "sum"), default="min")
parser.add_argument("--filters", choices=("shuffle", "shuffle-bytedelta"), default="shuffle")
parser.add_argument("--codec", choices=("zstd", "blosclz", "lz4"), default="zstd")
args = parser.parse_args()
if args.reduction != "min" and args.transport != "reader":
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

import numpy as np  # noqa: E402 -- isolated dependency paths must be selected first

import blosc2  # noqa: E402 -- never import the shared editable installation

assert Path(blosc2.__file__).is_relative_to(args.package)
assert Path(blosc2.blosc2_ext.__file__).is_relative_to(args.package)
blosc2.set_nthreads(4)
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
start = time.perf_counter_ns()
expr = blosc2.lazyexpr(f"{args.reduction}(x + 1)", {"x": array})
setup_ms = (time.perf_counter_ns() - start) / 1e6
jit = args.jit == "on"
expected = 1.0 if args.reduction == "min" else args.size * (args.size + 1) / 2


def execute():
    return expr.compute(jit=jit, _getitem=True)


start = time.perf_counter_ns()
value = execute()
cold_compute_ms = (time.perf_counter_ns() - start) / 1e6
assert value == expected
cold_report = dict(expr._native_execution_report)
for _ in range(2):
    assert execute() == expected
samples = []
for _ in range(args.repeat):
    start = time.perf_counter_ns()
    value = execute()
    samples.append((time.perf_counter_ns() - start) / 1e6)
    assert value == expected
report = expr._native_execution_report
assert report["backend"] == ("menudet-jit" if jit else "menudet-interpreter")
assert report["fp_flags"] == 0
assert cold_report["backend"] == report["backend"]
assert cold_report["route"] == report["route"]
assert cold_report["fp_flags"] == 0
if args.transport == "legacy":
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
    nblocks = (args.size + 4095) // 4096
    assert report["jit_calls"] == (nblocks if jit else 0)
    assert report["interpreter_calls"] == (0 if jit else nblocks)
    if args.transport == "prefilter":
        # The API's generic typed-storage route name does not distinguish this
        # compile-time experiment. Prove the requested transport actually ran:
        # block decodes and block-sized buffers, not the reader's chunk cache.
        assert report["decodes"] == nblocks
        assert report["decode_bytes"] == 4 * 4096 * 8
    else:
        assert report["decodes"] == (args.size + 262143) // 262144
        if args.reduction == "min":
            assert report["decode_bytes"] == 4 * 262144 * 8
print(
    json.dumps(
        {
            "transport": args.transport,
            "reduction": args.reduction,
            "jit": jit,
            "codec": array.cparams.codec.name,
            "clevel": array.cparams.clevel,
            "splitmode": array.cparams.splitmode.name,
            "filters": [value.name for value in array.cparams.filters],
            "filters_meta": array.cparams.filters_meta,
            "input_compressed_bytes": array.schunk.cbytes,
            "logical_input_bytes": logical_bytes,
            "package": str(args.package),
            "extension": blosc2.blosc2_ext.__file__,
            "median_ms": statistics.median(samples),
            "setup_ms": setup_ms,
            "cold_compute_ms": cold_compute_ms,
            "cold_total_ms": setup_ms + cold_compute_ms,
            "cold_gbps": logical_bytes / (setup_ms + cold_compute_ms) / 1e6,
            "warm_gbps": logical_bytes / statistics.median(samples) / 1e6,
            "samples_ms": samples,
            "cold_report": cold_report,
            "report": report,
        }
    )
)
