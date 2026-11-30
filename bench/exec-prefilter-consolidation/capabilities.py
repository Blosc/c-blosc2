"""Probe the same native capability contracts against isolated A/B/C/P packages."""

import argparse
import json
import os
import sys
import sysconfig
import tempfile
from pathlib import Path

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--package", type=Path, required=True)
parser.add_argument("--variant", choices=("a", "b", "c", "prototype"), required=True)
parser.add_argument("--work", type=Path, required=True)
parser.add_argument("--case")
args = parser.parse_args()
sys.path[:0] = [str(args.package), sysconfig.get_path("purelib"), sysconfig.get_path("platlib")]
os.environ.pop("BLOSC2_BENCH_PREFILTER_MIN", None)
os.environ.pop("BLOSC2_BENCH_UNIFIED_PREFILTER", None)
if args.variant in ("b", "c"):
    os.environ["BLOSC2_BENCH_UNIFIED_PREFILTER"] = "1"
if args.variant == "prototype":
    os.environ["BLOSC2_BENCH_PREFILTER_MIN"] = "1"
os.environ["BLOSC2_BENCH_PREFILTER_DRIVER"] = "static"
os.environ["BLOSC2_BENCH_SECONDARY_MODE"] = "split"

import blosc2
import numpy as np
from blosc2.graph_plan import NativeGraph

assert Path(blosc2.__file__).is_relative_to(args.package)
assert Path(blosc2.blosc2_ext.__file__).is_relative_to(args.package)
blosc2.set_nthreads(4)
results = []
for jit in (False, True):
    for case in (
        "map64",
        "map32",
        "mapint",
        "pair",
        "mixed",
        "frame",
        "nd",
        "broadcast",
        "stored-native",
        "stored-native-nd",
        "min",
        "max",
        "sum",
        "any",
        "all",
        "mean",
        "var",
        "argmin",
        "axis",
        "empty",
        "decode-budget",
        "gather-budget",
        "worker-budget",
        "raise-mask",
        "alias",
    ):
        if args.case and case != args.case:
            continue
        if args.variant == "prototype" and case not in ("map64", "pair", "min"):
            results.append({"case": case, "jit": jit, "status": "out-of-scope"})
            continue
        with tempfile.TemporaryDirectory(dir=args.work) as directory:
            try:
                shape = (17, 19) if case in ("nd", "broadcast", "axis", "stored-native-nd") else (1027,)
                if case == "empty":
                    shape = (0,)
                dtype = np.float32 if case == "map32" else np.int32 if case == "mapint" else np.float64
                values = np.arange(np.prod(shape), dtype=dtype).reshape(shape)
                chunks = (8, 11) if len(shape) == 2 else (47,)
                blocks = (3, 5) if len(shape) == 2 else (13,)
                options = {"urlpath": str(Path(directory) / "input.b2nd")} if case == "frame" else {}
                x = blosc2.asarray(values, chunks=chunks, blocks=blocks, **options)
                inputs = {"x": x}
                source = "x + 1"
                expected = values + 1
                if case in ("pair", "mixed", "broadcast"):
                    y = values * 0.5 - 3 if case != "broadcast" else np.arange(19, dtype=dtype)
                    inputs["y"] = y if case == "mixed" else blosc2.asarray(y, chunks=(41,), blocks=(7,))
                    source, expected = "x + y", values + y
                if case in ("min", "max", "sum", "any", "all", "mean", "var", "argmin"):
                    source = f"{case}(x)"
                    expected = getattr(np, case)(values)
                if case == "axis":
                    source, expected = "sum(x, axis=1)", np.sum(values, axis=1)
                if case == "raise-mask":
                    source = "x / x"
                plan = NativeGraph.from_expression(
                    source, {name: value.dtype for name, value in inputs.items()}, jit=jit
                )
                schedule = plan.specialize(
                    {name: (value.dtype, value.shape) for name, value in inputs.items()}, 13
                )
                budgets = {"workers": 4, "max_worker_scratch": 1 << 20}
                if case.startswith("stored-native"):
                    budgets["out"] = blosc2.empty(
                        shape,
                        dtype=dtype,
                        chunks=chunks,
                        blocks=blocks,
                        cparams={"codec": blosc2.Codec.LZ4, "clevel": 1},
                    )
                if case in ("sum", "axis"):
                    budgets["workers"] = 1
                if case == "decode-budget":
                    budgets["max_decode_bytes"] = 0
                if case == "gather-budget":
                    budgets["max_gather_bytes"] = 0
                if case == "worker-budget":
                    budgets["max_worker_scratch"] = 0
                if case == "alias":
                    inputs["y"] = values
                    plan = NativeGraph.from_expression("x + y", {"x": x.dtype, "y": values.dtype}, jit=jit)
                    schedule = plan.specialize(
                        {"x": (x.dtype, x.shape), "y": (values.dtype, values.shape)}, 13
                    )
                    budgets["out"] = values
                actual, report = schedule.execute_arrays(
                    inputs, raise_mask=1 if case == "raise-mask" else 0, **budgets
                )
                if isinstance(actual, blosc2.NDArray):
                    actual = actual[:]
                np.testing.assert_allclose(actual, expected, rtol=1e-6, equal_nan=True)
                results.append({"case": case, "jit": jit, "status": "ok", "report": report})
            except (
                AssertionError,
                ValueError,
                TypeError,
                blosc2.MenudetError,
                NotImplementedError,
            ) as error:
                results.append(
                    {
                        "case": case,
                        "jit": jit,
                        "status": "error",
                        "error_type": type(error).__name__,
                        "error": str(error),
                    }
                )
print(json.dumps({"variant": args.variant, "package": str(args.package), "cases": results}, default=str))
