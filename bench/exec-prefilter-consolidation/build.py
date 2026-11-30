"""Build isolated B/C extensions with one reusable, already configured wheel tree."""

import argparse
import json
import shutil
import subprocess
import sys
from pathlib import Path

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--repo", type=Path, required=True)
parser.add_argument("--python-repo", type=Path, required=True)
parser.add_argument("--wheel-build", type=Path, required=True)
parser.add_argument("--work", type=Path, required=True)
args = parser.parse_args()
subprocess.run([
    sys.executable, str(Path(__file__).with_name("materialize.py")),
    "--repo", str(args.repo), "--work", str(args.work),
], check=True)
records = []
for variant, source in (
    ("b", args.work / "source-b"), ("c", args.work / "source-c"), ("restore", args.repo)
):
    command = [
        "cmake", "-S", str(args.python_repo), "-B", str(args.wheel_build),
        "-DFETCHCONTENT_SOURCE_DIR_BLOSC2=" + str(source),
    ]
    with (args.work / f"build-{variant}.log").open("w") as log:
        subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, check=True)
        subprocess.run(
            ["cmake", "--build", str(args.wheel_build), "--parallel", "4"],
            stdout=log, stderr=subprocess.STDOUT, check=True,
        )
    extension = args.wheel_build / "blosc2_ext.abi3.so"
    if variant != "restore":
        package = args.work / f"package-{variant}"
        shutil.copytree(args.work / "package-a", package, dirs_exist_ok=True)
        shutil.copy2(extension, package / "blosc2/blosc2_ext.abi3.so")
        records.append({"variant": variant, "source": str(source), "extension_bytes": extension.stat().st_size})
    print(f"{variant}: build PASS ({source})", flush=True)
(args.work / "build-summary.json").write_text(json.dumps(records, indent=2) + "\n")
