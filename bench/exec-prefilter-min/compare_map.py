"""Interleave fresh-process reader/prefilter uncompressed-map measurements."""

import argparse
import itertools
import json
import statistics
import subprocess
import sys
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--package", type=Path, required=True)
    parser.add_argument("--results", type=Path, required=True)
    parser.add_argument("--rounds", type=int, default=5)
    parser.add_argument("--sizes", type=int, nargs="+", default=[8191, 16_000_019])
    parser.add_argument(
        "--layouts", nargs="+", choices=("none", "aligned", "chunk", "offset", "blocks"), default=["none"]
    )
    parser.add_argument("--worker-counts", type=int, nargs="+", choices=(1, 4), default=[1, 4])
    parser.add_argument("--secondary-cache", choices=("on", "off"), default="on")
    parser.add_argument("--drivers", nargs="+", choices=("dynamic", "static"), default=["dynamic"])
    parser.add_argument("--modes", nargs="+", choices=("gather", "split"), default=["gather"])
    parser.add_argument(
        "--filter-pipelines",
        nargs="+",
        choices=("shuffle", "shuffle-bytedelta"),
        default=["shuffle", "shuffle-bytedelta"],
    )
    args = parser.parse_args()
    if args.rounds < 2 or any(size < 1 for size in args.sizes):
        parser.error("require at least two rounds and positive sizes")
    runs = []
    runner = Path(__file__).with_name("lazyexpr.py")
    cases = list(
        itertools.product(
            args.sizes,
            args.worker_counts,
            args.filter_pipelines,
            ("off", "on"),
            args.layouts,
            args.drivers,
            args.modes,
        )
    )
    for round_id in range(args.rounds):
        for size, workers, filters, jit, layout, driver, mode in cases:
            transports = ("reader", "prefilter") if round_id % 2 == 0 else ("prefilter", "reader")
            for transport in transports:
                command = [
                    sys.executable,
                    "-S",
                    str(runner),
                    "--package",
                    str(args.package),
                    "--transport",
                    transport,
                    "--jit",
                    jit,
                    "--codec",
                    "lz4",
                    "--filters",
                    filters,
                    "--reduction",
                    "map",
                    "--size",
                    str(size),
                    "--workers",
                    str(workers),
                    "--second-layout",
                    layout,
                    "--secondary-cache",
                    args.secondary_cache,
                    "--driver",
                    driver,
                    "--secondary-mode",
                    mode,
                ]
                if workers == 1 or size < 16_000_000 or layout != "none":
                    command.append("--require-native")
                result = subprocess.run(command, capture_output=True, text=True, check=False)
                if result.returncode:
                    raise RuntimeError(f"{command!r}\n{result.stderr}")
                runs.append(
                    {"round": round_id, "size": size, "pipeline": filters, **json.loads(result.stdout)}
                )
        # Preserve completed rounds outside the repository even if a long run
        # is interrupted. No serialization is inside a measured compute call.
        args.results.write_text(json.dumps({"runs": runs}, indent=2) + "\n")
    summary = []
    print(
        "     Items  Config/Used  Layout   Driver   Mode    Filters            JIT  Transport   Cold ms  Warm ms   GB/s"
    )
    for size, workers, filters, jit, layout, driver, mode in cases:
        for transport in ("reader", "prefilter"):
            selected = [
                run
                for run in runs
                if (
                    run["size"],
                    run["workers"],
                    run["pipeline"],
                    run["jit"],
                    run["transport"],
                    run["second_layout"],
                    run["driver"],
                    run["secondary_mode"],
                )
                == (size, workers, filters, jit == "on", transport, layout, driver, mode)
            ]
            row = {
                "size": size,
                "workers": workers,
                "filters": filters,
                "jit": jit == "on",
                "transport": transport,
                "layout": layout,
                "secondary_cache": args.secondary_cache,
                "driver": driver,
                "mode": mode,
            }
            for key in (
                "setup_ms",
                "cold_compute_ms",
                "cold_total_ms",
                "median_ms",
                "cold_gbps",
                "warm_gbps",
            ):
                row[key] = statistics.median(run[key] for run in selected)
            row["report"] = selected[0]["report"]
            row["require_native"] = selected[0]["require_native"]
            row["actual_workers"] = row["report"]["requested_workers"]
            summary.append(row)
            print(
                f"{size:10d}       {workers:d}/{row['actual_workers']:d}  {layout:7s}  "
                f"{driver:7s}  {mode:6s}  {filters:17s}  {jit:3s}  "
                f"{transport:9s}  {row['cold_total_ms']:7.3f}  "
                f"{row['median_ms']:7.3f}  {row['warm_gbps']:5.2f}",
                flush=True,
            )
    args.results.write_text(json.dumps({"summary": summary, "runs": runs}, indent=2) + "\n")


if __name__ == "__main__":
    main()
