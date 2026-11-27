#!/usr/bin/env python3
"""Builds the run list for runner.py from campaign files (plan 5.2).

Campaign file (tools/bench/campaign/<stack>.yaml):

    stack: parsecs
    firmware:                       # per configuration, per board (paths relative to the file)
      C0: {master: ..., comm: ..., mobility: ..., pm: ...}
    est_cycle_ms: {W1: 240, W2: 9000}     # for the --dry-run time estimate
    sessions:
      - name: E1_C0_s1              # a session = one firmware, one reset, runs without re-flash
        config: C0
        shuffle: false              # E1 sessions have one run; others are shuffled
        runs:
          - {exp: E1, params: {w: 1, slaves: 3}, target: {n: 5000}, min_s: 300, max_s: 1200}

Output: one YAML with the sessions in random order across stacks and the
runs of each session in random order (unless shuffle: false), both from a
fixed seed, which is written into the output.

    run_order.py campaign/*.yaml --seed 1 --campaign pilot -o plan.yaml
"""
from __future__ import annotations

import argparse
import random
import sys
from pathlib import Path

import yaml

BOARDS = ("master", "comm", "mobility", "pm")
REQUIRED_RUN = ("exp", "target", "min_s", "max_s")


def load_campaign(path: Path) -> dict:
    c = yaml.safe_load(path.read_text())
    errs = []
    for k in ("stack", "firmware", "sessions"):
        if k not in c:
            errs.append(f"missing '{k}'")
    for s in c.get("sessions", []):
        if s.get("config") not in c.get("firmware", {}):
            errs.append(f"session {s.get('name')}: config {s.get('config')} has no firmware")
        for r in s.get("runs", []):
            for k in REQUIRED_RUN:
                if k not in r:
                    errs.append(f"session {s.get('name')}: run {r.get('exp')} missing '{k}'")
            if r.get("max_s", 0) < r.get("min_s", 0):
                errs.append(f"session {s.get('name')}: run {r.get('exp')} max_s < min_s")
    if errs:
        raise ValueError(f"{path}: " + "; ".join(errs))
    base = path.parent
    for cfg, fw in c["firmware"].items():
        for b, p in fw.items():
            if b not in BOARDS:
                raise ValueError(f"{path}: unknown board '{b}'")
            fw[b] = str((base / p).resolve()) if not Path(p).is_absolute() else p
    return c


def build(campaigns: list[dict], seed: int, campaign_name: str) -> dict:
    rng = random.Random(seed)
    sessions = []
    for c in campaigns:
        for s in c["sessions"]:
            runs = [dict(r) for r in s["runs"]]
            if s.get("shuffle", True):
                rng.shuffle(runs)
            sessions.append({
                "stack": c["stack"], "name": s["name"], "config": s["config"],
                "firmware": c["firmware"][s["config"]], "slaves": s.get("slaves", c.get("slaves", [0, 1])),
                "est_cycle_ms": c.get("est_cycle_ms", {}), "git": s.get("git", c.get("git")),
                "runs": runs,
            })
    rng.shuffle(sessions)
    return {"campaign": campaign_name, "seed": seed, "sessions": sessions}


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("campaigns", nargs="+")
    ap.add_argument("--seed", type=int, default=20261127)
    ap.add_argument("--campaign", default="pilot", choices=["pilot", "final", "check"])
    ap.add_argument("-o", "--out", default="-")
    a = ap.parse_args(argv)
    plan = build([load_campaign(Path(p)) for p in a.campaigns], a.seed, a.campaign)
    text = yaml.safe_dump(plan, sort_keys=False)
    if a.out == "-":
        sys.stdout.write(text)
    else:
        Path(a.out).write_text(text)
        n = sum(len(s["runs"]) for s in plan["sessions"])
        print(f"{len(plan['sessions'])} sessions, {n} runs -> {a.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
