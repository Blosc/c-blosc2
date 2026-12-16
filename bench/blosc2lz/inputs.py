"""Generate synthetic controls locally. Pass --fetch to also get the six real arrays."""
import argparse
import gzip
import hashlib
from pathlib import Path
import subprocess
import tempfile

import numpy as np

HF = "https://huggingface.co/"
XGC = HF + "datasets/sdrbench/xgc/resolve/f2518596a116a47c2e439417e17f4d9458012ccb/xgc/xgc.3d.08400.bp_"
SOURCES = {
    # URL, SHA-256 of raw benchmark input, optional (offset, length) in safetensors.
    "xgc": (XGC + "dpot_20694x512_double",
            "7a0d89bda7423a68f32f3f33bd32510a9a2721f358f9d055cc1dcebc66a062a4", None),
    "iden": (XGC + "iden_20694x512_double",
             "2bf5d2378c9d24c84fc66e9ff552a774271c375cbc811c87f71c3dc264e82a0a", None),
    "miranda": (HF + "datasets/sdrbench/miranda/resolve/cd543db67fcb47de3c645312f2db9a27198a9af7/"
                "256x384x384/density.d64",
                "efa4b4120f8dd63734b026538e1cc6ea4fadc7fc2d7b8d14ae1ba81629eb6237", None),
    "qwen": (HF + "Qwen/Qwen2.5-7B/resolve/d149729398750b98c0af14eb82c78cfe92750796/"
             "model-00001-of-00004.safetensors?download=true&tensor=down_proj",
             "0a78c49969276dc140240a562db64368a2c58e9ee8a2549fe46e0bbcc16ef132", (1090011296, 135790592)),
    "gpt2": (HF + "openai-community/gpt2/resolve/607a30d783dfa663caf39e06633721c8d4cfcd7e/"
             "model.safetensors?download=true&tensor=wte",
             "e182e433b37dbdb47448e0413c840edf6965113c1fc8048c63b69795d8cf875a", (287223763, 154389504)),
    "terrain8": ("https://s3.amazonaws.com/elevation-tiles-prod/skadi/N46/N46E007.hgt.gz",
                 "a03f006f72eb13542324d0b7a01dd33ec83240d0f19488b2902f747a55346a5b", None),
}


def verify(path, expected):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    if digest.hexdigest() != expected:
        raise ValueError(f"Incorrect SHA-256 for {path}: {digest.hexdigest()}")


def fetch(directory):
    for name, (url, digest, span) in SOURCES.items():
        dest = directory / name
        if dest.exists():
            verify(dest, digest)
            continue
        with tempfile.TemporaryDirectory(dir=directory) as tmp:
            raw = Path(tmp) / name
            cmd = ["curl", "-fsSL", "--retry", "3", "--max-time", "600", "-o", str(raw)]
            if span:
                start, size = span
                cmd += ["--range", f"{start}-{start+size-1}", "--max-filesize", str(size)]
            print("Fetching", name, flush=True)
            subprocess.run(cmd + [url], check=True)
            if name == "terrain8":
                tile = np.frombuffer(gzip.decompress(raw.read_bytes()), dtype=">i2").reshape(3601, 3601)
                tile[768:2816, 768:2816].astype("<i2").tofile(raw)
            verify(raw, digest)
            raw.replace(dest)


def controls(directory):
    # Four groups of blocks with random outer planes, a compressible head,
    # a compressible tail and a distribution change after element 128.
    rng = np.random.default_rng(815)
    for width in (2, 4, 8):
        data = rng.integers(0, 256, (128, 131072 // width, width), dtype="u1")
        data[:, :, 1] &= 0x8f
        data[32:64, :, 0] &= 0xfe
        data[64:96, :, -1] &= 0x7f
        data[96:, 128:, :] = 0
        dest = directory / f"switch{width}"
        if dest.exists():
            verify(dest, hashlib.sha256(data).hexdigest())
        else:
            data.tofile(dest)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--fetch", action="store_true")
    args = parser.parse_args()
    args.directory.mkdir(exist_ok=True, parents=True)
    controls(args.directory)
    if args.fetch:
        fetch(args.directory)
