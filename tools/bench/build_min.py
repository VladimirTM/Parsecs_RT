#!/usr/bin/env python3
"""Builds the MIN bench images for the campaign file (campaign/min.yaml).

Same model as build_parsecs.py: one configuration per call, every image a
separate CMake build directory (build-bench/min/<config>/_build/<board>/),
the .elf copied to build-bench/min/<config>/<board>.elf, the path the
campaign files use, and a manifest.json per configuration (git, gcc, cmake
arguments, sha256 and size of each .elf).

    python3 build_min.py --config C0        (C0, C1, C1K1; master, comm, mobility, pm)

Needs arm-none-eabi-gcc, cmake and ninja on PATH (or --toolchain-bin /
--cmake / --generator) and the submodule third_party/min. The bench
toolchain is pinned (bench/README.md, "Toolchain"): another gcc version stops
the build unless --any-gcc is given.
"""
from __future__ import annotations

import argparse
import datetime as dt
import hashlib
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BENCH_GCC = "13.3.1"     # xPack GNU Arm Embedded GCC 13.3.1-1.1, plan 3.1
SLAVE_INDEX = {"comm": 0, "mobility": 1, "pm": 2}
BOARDS = ["master", "comm", "mobility", "pm"]
CONFIGS = {c: ["-DBENCH_MIN_CONFIG=" + c] for c in ("C0", "C1", "C1K1")}


def run(argv, log):
    with open(log, "w") as f:
        r = subprocess.run(argv, stdout=f, stderr=subprocess.STDOUT)
    if r.returncode != 0:
        sys.stdout.write(Path(log).read_text()[-4000:])
        raise SystemExit(f"failed: {' '.join(map(str, argv))} (log: {log})")


def build(src: Path, cfg: str, board: str, out: Path, a) -> Path:
    proj = src / ("BENCH_MIN_master" if board == "master" else "BENCH_MIN_slave")
    bd = out / "_build" / board
    bd.mkdir(parents=True, exist_ok=True)
    args = [a.cmake, "-S", str(proj), "-B", str(bd), "-G", a.generator, f"-DCMAKE_BUILD_TYPE={a.build_type}"]
    args += CONFIGS[cfg]
    if board != "master":
        args.append(f"-DBENCH_SLAVE_INDEX={SLAVE_INDEX[board]}")
    run(args, bd / "configure.log")
    run([a.cmake, "--build", str(bd)], bd / "build.log")
    elf = next(bd.glob("*.elf"))
    dst = out / f"{board}.elf"
    shutil.copy2(elf, dst)
    return dst


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--config", required=True, choices=sorted(CONFIGS))
    ap.add_argument("--src", default=str(ROOT), help="repository root to build (default: this one)")
    ap.add_argument("--out", default=str(ROOT / "build-bench" / "min"))
    ap.add_argument("--boards", help="comma list (default: master,comm,mobility,pm)")
    ap.add_argument("--build-type", default="Debug", help="the build type of the PARSECS images (default Debug)")
    ap.add_argument("--generator", default="Ninja")
    ap.add_argument("--cmake", default="cmake")
    ap.add_argument("--toolchain-bin", help="directory of arm-none-eabi-gcc, prepended to PATH")
    ap.add_argument("--any-gcc", action="store_true", help="build with another arm-none-eabi-gcc than the bench one")
    a = ap.parse_args(argv)
    if a.toolchain_bin:
        os.environ["PATH"] = a.toolchain_bin + os.pathsep + os.environ["PATH"]
    src = Path(a.src).resolve()
    if not (src / "third_party" / "min" / "target" / "min.c").exists():
        raise SystemExit("third_party/min is empty: git submodule update --init third_party/min")
    out = Path(a.out).resolve() / a.config
    out.mkdir(parents=True, exist_ok=True)
    boards = a.boards.split(",") if a.boards else BOARDS
    gcc = shutil.which("arm-none-eabi-gcc")
    if gcc is None:
        raise SystemExit("arm-none-eabi-gcc not found (use --toolchain-bin)")
    gcc_version = subprocess.run([gcc, "-dumpversion"], capture_output=True, text=True).stdout.strip()
    gcc_banner = subprocess.run([gcc, "--version"], capture_output=True, text=True).stdout.splitlines()[0]
    if gcc_version != BENCH_GCC and not a.any_gcc:
        raise SystemExit(f"arm-none-eabi-gcc {gcc_version}, the bench toolchain is {BENCH_GCC} (bench/README.md); "
                         "--any-gcc to build anyway")
    git = subprocess.run(["git", "rev-parse", "--short", "HEAD"], cwd=src, capture_output=True, text=True).stdout.strip()
    size = shutil.which("arm-none-eabi-size")
    manifest = {"stack": "min", "config": a.config, "git": git, "gcc": gcc_banner, "build_type": a.build_type,
                "cmake_args": CONFIGS[a.config], "built": dt.datetime.now().isoformat(timespec="seconds"),
                "images": {}}
    for b in boards:
        elf = build(src, a.config, b, out, a)
        h = hashlib.sha256(elf.read_bytes()).hexdigest()
        sz = subprocess.run([size, str(elf)], capture_output=True, text=True).stdout.splitlines()[-1] if size else ""
        text, data, bss = (sz.split()[:3] + ["", "", ""])[:3]
        manifest["images"][b] = {"elf": elf.name, "sha256": h, "text": text, "data": data, "bss": bss,
                                 "slave_index": SLAVE_INDEX.get(b)}
        print(f"{a.config:5s} {b:9s} {elf}  sha256 {h[:12]}  text {text} data {data} bss {bss}")
    (out / "manifest.json").write_text(json.dumps(manifest, indent=2))
    print(f"{a.config}: git {git}, {gcc_banner} -> {out / 'manifest.json'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
