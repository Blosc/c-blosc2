"""Materialize B/C source snapshots and count actual production-source changes.

A must be a pre-candidate snapshot. C physically removes the chunk-reader
implementation, retaining its ABI as a prefilter-only adapter. Nothing in the
working checkout is deleted. All generated sources/reports belong outside it.
"""

import argparse
import difflib
import json
import shutil
import subprocess
from pathlib import Path


def snapshot(repo, destination):
    files = subprocess.check_output(
        ["git", "ls-files", "--cached", "--others", "--exclude-standard"], cwd=repo, text=True
    ).splitlines()
    for name in files:
        source = repo / name
        if source.is_file():
            target = destination / name
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(source, target)


def changes(before, after):
    added = deleted = 0
    for line in difflib.unified_diff(before.splitlines(), after.splitlines(), n=0):
        if line.startswith("+") and not line.startswith("+++"):
            added += 1
        if line.startswith("-") and not line.startswith("---"):
            deleted += 1
    return {"added": added, "deleted": deleted, "net": added - deleted}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo", type=Path, required=True)
    parser.add_argument("--work", type=Path, required=True)
    args = parser.parse_args()
    snapshot(args.repo, args.work / "source-b")
    shutil.copytree(args.work / "source-b", args.work / "source-c", dirs_exist_ok=True)
    source = args.work / "source-c/blosc/b2nd-exec-storage.c"
    text = source.read_text()
    start = text.index("static me_status storage_decode_chunk(")
    end = text.index("me_status b2nd_exec_execute_arrays(", start)
    original = text[start:end]
    signature = original[original.index("me_status b2nd_exec_execute_arrays_ex(") :]
    signature = signature[: signature.index("{") + 1]
    adapter = (
        signature
        + """
    return b2nd_exec_execute_prefilter_arrays(schedule, arrays, views, ninputs, output,
        raise_mask, max_decode_bytes, max_gather_bytes, jobs, report, error);
}

"""
    )
    text = text[:start] + adapter + text[end:]
    text = text.replace("#define STORAGE_CHUNK_CACHE_SLOTS 8\n", "")
    state_end = text.index("} storage_input;")
    state, rest = text[:state_end], text[state_end:]
    for field in (
        "    unsigned char *decoded;\n",
        "    unsigned char *chunk_cache;\n",
        "    size_t nslots, clock;\n",
        "    int64_t cached_chunks[STORAGE_CHUNK_CACHE_SLOTS];\n",
        "    size_t ages[STORAGE_CHUNK_CACHE_SLOTS];\n",
        "    size_t dom_ndim, reduction_lanes;\n",
        "    int64_t dom_shape[B2ND_EXEC_MAX_RANK];\n",
        "    bool is_reduction, reduced_axis[B2ND_EXEC_MAX_RANK], fast_linear;\n",
    ):
        assert state.count(field) == 1, field
        state = state.replace(field, "")
    text = state + rest
    source.write_text(text)
    assert "static me_status storage_decode_chunk(" not in text
    assert ".read = storage_read," not in text
    files = ["blosc/b2nd-exec-storage.c", "blosc/b2nd-exec-storage.h", "blosc/b2nd-exec-api.c"]
    report = {}
    for before, after in (("a", "b"), ("b", "c"), ("a", "c")):
        rows = {}
        for name in files:
            rows[name] = changes(
                (args.work / f"source-{before}" / name).read_text(),
                (args.work / f"source-{after}" / name).read_text(),
            )
        rows["total"] = {key: sum(row[key] for row in rows.values()) for key in ("added", "deleted", "net")}
        report[f"{before}->{after}"] = rows
    (args.work / "source-metrics.json").write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
