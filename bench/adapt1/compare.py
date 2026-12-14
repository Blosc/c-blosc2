"""Compare two bench_adapt1 executables and emit a compact paired CSV."""
import argparse
import csv
import io
from pathlib import Path
from statistics import median
import subprocess
import sys

# The harness uses the input kind to select element width in auto mode.
KINDS = {
    "xgc": "xgc iden miranda mixed clock hanford livingston normal64 switch8",
    "f32": "gpt2 alex1 alex4 waves noise walk32 switch4",
    "u16": "qwen terrain8 pair walk16 switch2",
}
FIELDS = ("bytes", "stored", "chunk", "block", "encoded", "bit_tags", "delta_tags", "copy_chunks")


def run(exe, path, kind, threads, seed):
    cmd = [str(exe.resolve()), kind, str(path), str(threads), str(seed), "8192", "auto"]
    output = subprocess.check_output(cmd, text=True)
    rows = list(csv.DictReader(io.StringIO(output)))
    grid = {(row["codec"], int(row["level"])): row for row in rows}
    expected = {(c, l) for c in ("BloscLZ", "LZ4") for l in (1, 5, 9)}
    if len(rows) != len(expected) or grid.keys() != expected:
        raise ValueError(f"Unexpected benchmark grid from {exe}")
    return grid


def compare(args, path, kind, threads):
    runs = []
    for seed in range(1, args.rounds + 1):
        order = [args.before, args.after]
        if seed % 2 == 0:
            order.reverse()
        pair = [run(exe, path, kind, threads, seed) for exe in order]
        if seed % 2 == 0:
            pair.reverse()
        runs.append(pair)

    for codec, level in sorted(runs[0][0]):
        pairs = [(a[codec, level], b[codec, level]) for a, b in runs]
        ref = pairs[0][0]
        record = [path.name, threads, codec, level, len(pairs), ref["ratio"]]
        for field in FIELDS:
            if any(row[field] != ref[field] for pair in pairs for row in pair):
                raise ValueError(f"Mismatch in {field} for {record}")
            record.append(ref[field])
        for op in ("encode", "decode"):
            before, after = zip(*[(float(a[op]), float(b[op])) for a, b in pairs])
            ratios = [b / a for a, b in zip(before, after)]
            record.extend([round(median(before), 4), round(median(after), 4),
                           round(100 * (median(ratios) - 1), 2), sum(r > 1 for r in ratios)])
        yield record


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("before", type=Path)
    parser.add_argument("after", type=Path)
    parser.add_argument("inputs", type=Path)
    parser.add_argument("--threads", type=int, nargs="+", default=[12])
    parser.add_argument("--rounds", type=int, default=6)
    args = parser.parse_args()
    if args.rounds < 1 or any(t < 1 for t in args.threads):
        parser.error("Use positive thread and round counts")
    files = [(args.inputs / name, kind) for kind, names in KINDS.items()
             for name in names.split() if (args.inputs / name).is_file()]
    if not files:
        parser.error("No recognized inputs found")
    writer = csv.writer(sys.stdout)
    writer.writerow(["data", "threads", "codec", "level", "rounds", "ratio", *FIELDS,
                     "encode_before", "encode_after", "encode_pct", "encode_wins",
                     "decode_before", "decode_after", "decode_pct", "decode_wins"])
    for threads in dict.fromkeys(args.threads):
        for path, kind in files:
            print(f"{threads}T {path.name}", file=sys.stderr, flush=True)
            writer.writerows(compare(args, path, kind, threads))
            sys.stdout.flush()


if __name__ == "__main__":
    main()
