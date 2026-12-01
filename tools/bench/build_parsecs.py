#!/usr/bin/env python3
"""Builds the PARSECS bench images for the campaign file (campaign/parsecs.yaml).

One configuration per call; every image is a separate CMake build directory
(build-bench/<config>/_build/<board>/) and the .elf is copied to
build-bench/<config>/<board>.elf, the path the campaign file uses.

    C0       python3 build_parsecs.py --config C0                          (from feature/bench-parsecs)
    C0_80k   python3 build_parsecs.py --config C0_80k                      (same tree, -DBENCH_I2C_HZ=80000)
    C0_nohp  python3 build_parsecs.py --config C0_nohp --src <worktree of feature/bench-parsecs-nohp>
    plain    python3 build_parsecs.py --config plain    (no -DBENCH: must be identical to main, see --compare)

--compare <dir> compares `arm-none-eabi-objdump -d` of the plain images with
the .elf files in <dir>/master.elf, <dir>/comm.elf (e.g. built from main).

Needs arm-none-eabi-gcc, cmake and ninja (CLion ships cmake and ninja) on
PATH, or --toolchain-bin / --cmake / --generator. The bench toolchain is pinned
(bench/README.md, "Toolchain"): another gcc version stops the build unless
--any-gcc is given. Every configuration gets a manifest.json (git, gcc,
cmake arguments, sha256 of each .elf).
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
CONFIGS = {
    "C0": {"boards": ["master", "comm", "mobility", "pm"], "args": ["-DBENCH=ON", "-DBENCH_CONFIG=C0"]},
    "C0_80k": {"boards": ["master", "comm", "mobility"],
               "args": ["-DBENCH=ON", "-DBENCH_CONFIG=C0_80k", "-DBENCH_I2C_HZ=80000"]},
    "C0_nohp": {"boards": ["master", "comm", "mobility"], "args": ["-DBENCH=ON", "-DBENCH_CONFIG=C0_nohp"]},
    "plain": {"boards": ["master", "comm"], "args": ["-DBENCH=OFF"]},
}


def run(argv, log):
    with open(log, "w") as f:
        r = subprocess.run(argv, stdout=f, stderr=subprocess.STDOUT)
    if r.returncode != 0:
        sys.stdout.write(Path(log).read_text()[-4000:])
        raise SystemExit(f"failed: {' '.join(map(str, argv))} (log: {log})")


def build(src: Path, cfg: str, board: str, out: Path, a) -> Path:
    proj = src / ("PARSECS_RT_master" if board == "master" else "PARSECS_RT_slave")
    bd = out / "_build" / board
    bd.mkdir(parents=True, exist_ok=True)
    args = [a.cmake, "-S", str(proj), "-B", str(bd), "-G", a.generator, f"-DCMAKE_BUILD_TYPE={a.build_type}"]
    args += CONFIGS[cfg]["args"]
    cflags = f"-DPARSECS_SLAVE_INDEX={SLAVE_INDEX[board]}" if board != "master" else ""
    args.append(f"-DCMAKE_C_FLAGS={cflags}")
    run(args, bd / "configure.log")
    run([a.cmake, "--build", str(bd)], bd / "build.log")
    elf = next(bd.glob("*.elf"))
    dst = out / f"{board}.elf"
    shutil.copy2(elf, dst)
    return dst


def disasm(elf: Path, objdump: str) -> str:
    txt = subprocess.run([objdump, "-d", "--no-show-raw-insn", str(elf)], check=True, capture_output=True,
                         text=True).stdout
    return "\n".join(txt.splitlines()[3:])     # drop the line with the file name


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--config", required=True, choices=sorted(CONFIGS))
    ap.add_argument("--src", default=str(ROOT), help="repository root to build (default: this one)")
    ap.add_argument("--out", default=str(ROOT / "build-bench"))
    ap.add_argument("--boards", help="comma list (default: all of the configuration)")
    ap.add_argument("--build-type", default="Debug", help="same as the CLion profile used for main (default Debug)")
    ap.add_argument("--generator", default="Ninja")
    ap.add_argument("--cmake", default="cmake")
    ap.add_argument("--toolchain-bin", help="directory of arm-none-eabi-gcc, prepended to PATH")
    ap.add_argument("--any-gcc", action="store_true", help="build with another arm-none-eabi-gcc than the bench one")
    ap.add_argument("--compare", help="directory with master.elf / comm.elf built from main (plain only)")
    a = ap.parse_args(argv)
    if a.toolchain_bin:
        os.environ["PATH"] = a.toolchain_bin + os.pathsep + os.environ["PATH"]
    src = Path(a.src).resolve()
    out = Path(a.out).resolve() / a.config
    out.mkdir(parents=True, exist_ok=True)
    boards = a.boards.split(",") if a.boards else CONFIGS[a.config]["boards"]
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
    manifest = {"config": a.config, "git": git, "gcc": gcc_banner, "build_type": a.build_type,
                "cmake_args": CONFIGS[a.config]["args"], "built": dt.datetime.now().isoformat(timespec="seconds"),
                "images": {}}
    for b in boards:
        elf = build(src, a.config, b, out, a)
        h = hashlib.sha256(elf.read_bytes()).hexdigest()
        sz = subprocess.run([size, str(elf)], capture_output=True, text=True).stdout.splitlines()[-1] if size else ""
        text, data, bss = (sz.split()[:3] + ["", "", ""])[:3]
        manifest["images"][b] = {"elf": elf.name, "sha256": h, "text": text, "data": data, "bss": bss,
                                 "slave_index": SLAVE_INDEX.get(b)}
        print(f"{a.config:8s} {b:9s} {elf}  sha256 {h[:12]}  text {text} data {data} bss {bss}")
    (out / "manifest.json").write_text(json.dumps(manifest, indent=2))
    print(f"{a.config}: git {git}, {gcc_banner} -> {out / 'manifest.json'}")
    if a.compare:
        if a.config != "plain":
            raise SystemExit("--compare is for --config plain")
        objdump = shutil.which("arm-none-eabi-objdump") or "arm-none-eabi-objdump"
        bad = 0
        for b in boards:
            ref = Path(a.compare) / f"{b}.elf"
            same = disasm(out / f"{b}.elf", objdump) == disasm(ref, objdump)
            print(f"objdump -d {b}: {'identical' if same else 'DIFFERENT'} to {ref}")
            bad += not same
        return 1 if bad else 0
    return 0


if __name__ == "__main__":
    sys.exit(main())
