"""Run isolated ARM64 A/B/C qualification, capability and paired compute measurements."""

import argparse
import itertools
import json
import os
import statistics
import subprocess
import sys
from pathlib import Path

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--work", type=Path, required=True)
parser.add_argument("--python-repo", type=Path, required=True)
parser.add_argument("--phase", choices=("tests", "benchmark"), required=True)
parser.add_argument("--rounds", type=int, default=5)
args = parser.parse_args()
here = Path(__file__).resolve().parent
runner = here.parent / "exec-prefilter-min/lazyexpr.py"


def run(command, env=None):
    return subprocess.run(command, capture_output=True, text=True, env=env, check=False)


if args.phase == "tests":
    subprocess.run(
        [
            sys.executable,
            str(here / "port_tests.py"),
            "--python-repo",
            str(args.python_repo),
            "--work",
            str(args.work),
        ],
        check=True,
    )
    summary = {}
    for variant in ("a", "b", "c", "prototype"):
        package = args.work / ("package-a" if variant == "prototype" else f"package-{variant}")
        result = run(
            [
                sys.executable,
                "-S",
                str(here / "capabilities.py"),
                "--package",
                str(package),
                "--variant",
                variant,
                "--work",
                str(args.work),
            ]
        )
        if result.returncode:
            raise RuntimeError(f"{variant} capabilities: {result.returncode}\n{result.stderr}")
        summary[variant] = {"capabilities": json.loads(result.stdout)}
        if variant != "prototype":
            repo = args.python_repo if variant == "a" else args.work / "ported-python-tests"
            env = os.environ.copy()
            env.pop("BLOSC2_BENCH_PREFILTER_MIN", None)
            env.pop("BLOSC2_BENCH_UNIFIED_PREFILTER", None)
            if variant != "a":
                env["BLOSC2_BENCH_UNIFIED_PREFILTER"] = "1"
            result = run(
                [
                    sys.executable,
                    str(repo / "scripts/qualify_execution_migration.py"),
                    "--package",
                    str(package),
                    "--artifact",
                    "off",
                    "--junit",
                    str(args.work / f"qualified-{variant}.xml"),
                ],
                env,
            )
            (args.work / f"qualified-{variant}.log").write_text(result.stdout + "\n" + result.stderr)
            summary[variant]["tests_returncode"] = result.returncode
            lines = [line for line in result.stdout.splitlines() if " passed" in line or " failed" in line]
            summary[variant]["tests_summary"] = lines[-1] if lines else result.stderr
            print(variant, summary[variant]["tests_summary"], flush=True)
    (args.work / "qualification.json").write_text(json.dumps(summary, indent=2) + "\n")
else:
    if args.rounds < 2:
        parser.error("at least two paired rounds are required")
    rows = []
    cases = [
        ("map", "none"),
        ("map", "aligned"),
        ("map", "offset"),
        ("map", "blocks"),
        ("min", "none"),
        ("sum", "none"),
        ("stored", "none"),
    ]
    for round_id in range(args.rounds):
        for (operation, layout), jit in itertools.product(cases, ("off", "on")):
            variants = ["a", "b", "c"]
            if operation in ("map", "min"):
                variants.append("prototype")
            if round_id % 2:
                variants.reverse()
            for variant in variants:
                package = args.work / ("package-a" if variant == "prototype" else f"package-{variant}")
                transport = (
                    "reader" if variant == "a" else "prefilter" if variant == "prototype" else "unified"
                )
                command = [
                    sys.executable,
                    "-S",
                    str(runner),
                    "--package",
                    str(package),
                    "--transport",
                    transport,
                    "--jit",
                    jit,
                    "--codec",
                    "lz4",
                    "--filters",
                    "shuffle-bytedelta",
                    "--reduction",
                    operation,
                    "--second-layout",
                    layout,
                    "--driver",
                    "static",
                    "--secondary-mode",
                    "split",
                ]
                if layout != "none":
                    command.append("--require-native")
                result = run(command)
                if result.returncode:
                    raise RuntimeError(f"{command!r}\n{result.stderr}")
                rows.append({"variant": variant, "round": round_id, **json.loads(result.stdout)})
        (args.work / "benchmark.json").write_text(json.dumps({"runs": rows}, indent=2) + "\n")
    summary = []
    print("Operation Layout   JIT   Variant    Cold ms  Warm ms  Input GB/s  Peak MiB")
    for (operation, layout), jit in itertools.product(cases, (False, True)):
        for variant in ("a", "b", "c", "prototype"):
            selected = [
                r
                for r in rows
                if (r["reduction"], r["second_layout"], r["jit"], r["variant"])
                == (operation, layout, jit, variant)
            ]
            if not selected:
                continue
            row = {"operation": operation, "layout": layout, "jit": jit, "variant": variant}
            for key in (
                "setup_ms",
                "cold_compute_ms",
                "cold_total_ms",
                "median_ms",
                "warm_gbps",
                "peak_rss_bytes",
            ):
                row[key] = statistics.median(r[key] for r in selected)
            row["report"] = selected[0]["report"]
            summary.append(row)
            print(
                f"{operation:9} {layout:8} {jit!s:5} {variant:9} "
                f"{row['cold_total_ms']:8.2f} {row['median_ms']:8.2f} "
                f"{row['warm_gbps']:10.2f} {row['peak_rss_bytes'] / 2**20:9.1f}"
            )
    (args.work / "benchmark.json").write_text(
        json.dumps({"summary": summary, "runs": rows}, indent=2) + "\n"
    )
