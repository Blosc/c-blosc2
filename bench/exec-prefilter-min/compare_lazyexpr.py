"""Interleave reader/prefilter LazyExpr.compute() timings in isolated packages."""

import argparse
import json
import platform
import statistics
import subprocess
import sys
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--candidate", type=Path, required=True)
    parser.add_argument("--legacy", type=Path, required=True)
    parser.add_argument("--results", type=Path, required=True)
    parser.add_argument("--rounds", type=int, default=4)
    parser.add_argument("--codec", choices=("zstd", "blosclz"), default="zstd")
    args = parser.parse_args()
    if args.rounds < 2:
        parser.error("at least two interleaved rounds are required")
    args.results.mkdir(parents=True, exist_ok=True)
    cases = [(transport, jit) for jit in ("off", "on") for transport in ("reader", "prefilter", "legacy")]
    timings = {}
    for round_id in range(args.rounds):
        for transport, jit in cases if round_id % 2 == 0 else reversed(cases):
            package = args.legacy if transport == "legacy" else args.candidate
            result = subprocess.run(
                [
                    sys.executable,
                    "-S",
                    str(Path(__file__).with_name("lazyexpr.py")),
                    "--package",
                    str(package.resolve()),
                    "--transport",
                    transport,
                    "--jit",
                    jit,
                    "--codec",
                    args.codec,
                ],
                text=True,
                capture_output=True,
                timeout=120,
                check=False,
            )
            (args.results / f"{transport}-{jit}-{round_id}.log").write_text(result.stdout + result.stderr)
            result.check_returncode()
            row = json.loads(result.stdout)
            timings.setdefault((transport, jit), []).append(row)
    summary = []
    for transport, jit in cases:
        rows = timings[transport, jit]
        warm = statistics.median(row["median_ms"] for row in rows)
        cold = statistics.median(row["cold_total_ms"] for row in rows)
        logical_bytes = rows[0]["logical_input_bytes"]
        summary.append(
            {
                "transport": transport,
                "jit": jit,
                "median_ms": warm,
                "cold_total_ms": cold,
                "cold_compute_ms": statistics.median(row["cold_compute_ms"] for row in rows),
                "setup_ms": statistics.median(row["setup_ms"] for row in rows),
                "cold_gbps": logical_bytes / cold / 1e6,
                "warm_gbps": logical_bytes / warm / 1e6,
                "round_medians_ms": [row["median_ms"] for row in rows],
                "cold_samples_ms": [row["cold_total_ms"] for row in rows],
            }
        )
    report = {
        "scope": "LazyExpr.compute(); local diagnostic, not stable-hardware acceptance",
        "cold_scope": "Expression construction plus first compute in each fresh child; excludes imports/input creation",
        "platform": platform.platform(),
        "items": 16_000_019,
        "workers": 4,
        "codec": args.codec,
        "rounds": args.rounds,
        "warmups_per_round": 3,
        "samples_per_round": 11,
        "cases": summary,
    }
    (args.results / "summary.json").write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
