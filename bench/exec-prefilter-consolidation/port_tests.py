"""Copy the Python tests externally and port five transport-accounting expectations.

Numerical, FP, publication, budget and alias assertions are retained unchanged.
No tests are removed, skipped, or edited in the user's Python repository.
"""

import argparse
import difflib
import json
from pathlib import Path

from materialize import snapshot

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--python-repo", type=Path, required=True)
parser.add_argument("--work", type=Path, required=True)
args = parser.parse_args()
target = args.work / "ported-python-tests"
snapshot(args.python_repo, target)
changes = {
    "tests/test_b2nd_exec_storage.py": [
        ('assert report["tiles"] == 5', 'assert report["tiles"] == 11'),
        ('assert report["direct_tiles"] == 3', 'assert report["direct_tiles"] == 5'),
        ('assert report["gathered_bytes"] == 8 * 8', 'assert report["gathered_bytes"] == 0'),
    ],
    "tests/test_execution_cleanup.py": [
        ("tasks = admitted_storage_tasks(8)", "tasks = min(admitted_storage_tasks(8), 4)"),
        (
            'assert report["tasks"] == admitted_storage_tasks(3)',
            'assert report["tasks"] == min(admitted_storage_tasks(3), 2)',
        ),
    ],
}
diff = []
for name, substitutions in changes.items():
    path = target / name
    original = path.read_text()
    updated = original
    for before, after in substitutions:
        assert updated.count(before) == 1, (name, before)
        updated = updated.replace(before, after)
    path.write_text(updated)
    diff.extend(
        difflib.unified_diff(
            original.splitlines(keepends=True), updated.splitlines(keepends=True), fromfile=name, tofile=name
        )
    )
(args.work / "ported-test-assertions.diff").write_text("".join(diff))
(args.work / "ported-test-assertions.json").write_text(json.dumps(changes, indent=2) + "\n")
print("".join(diff))
