#!/usr/bin/env python3
"""Automatic validation of one run directory (plan 5.3).

    run_dir/meta.json          what was requested (written by runner.py)
    run_dir/master.log, comm.log, mobility.log [, pm.log]
    run_dir/capture/digital.csv   (Saleae digital export)

Checks:
 1. target  - master RUN_END with reason=target, or reason=cap (accepted, marked "capped")
 2. crossval - DWT RTT vs PE7 pulse < 1 us for every sample (crossval.py)
 3. complete - no missing bench lines (line counter) on any board, no dropped
               samples/events in the firmware buffers, consecutive sample
               sequence numbers, PE14 exactly one pulse, capture time monotonic
 4. config  - BOOT headers (stack, cfg, git, board index) and RUN_START
              parameters equal the request; slaves report id_ok=1

Writes run_dir/validation.json; exit code 0 if every check passes.
"""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

import numpy as np

import crossval
import parse_log
from saleae_csv import Digital, find_digital_csv

SLAVE_INDEX = {"comm": 0, "mobility": 1, "pm": 2}


def _check(name, ok, **detail):
    return {"name": name, "ok": bool(ok), **detail}


def validate(run_dir, require_capture=True) -> dict:
    d = Path(run_dir)
    meta = json.loads((d / "meta.json").read_text())
    checks = []
    logs = {}
    for b in ["master"] + list(meta.get("slaves", ["comm", "mobility"])):
        p = d / f"{b}.log"
        logs[b] = parse_log.parse_file(p) if p.exists() else None

    m = logs["master"]
    run = m.last_run if m else None

    # 1. target
    if run is None or run.end is None:
        checks.append(_check("target", False, reason="no RUN_END in master.log"))
        capped = False
    else:
        reason = run.end.get("reason")
        capped = reason == "cap"
        checks.append(_check("target", reason in ("target", "cap"), reason=reason, capped=capped,
                             n=int(run.end.get("n", 0)), ev=int(run.end.get("ev", 0)),
                             target=run.target))

    # 2. cross-validation (and the capture checks of 3)
    csv = find_digital_csv(d / "capture") if (d / "capture").exists() else None
    dig = None
    if csv is None:
        checks.append(_check("crossval", not require_capture, reason="no capture"))
    elif run is None:
        checks.append(_check("crossval", False, reason="no run"))
    else:
        dig = Digital.load(csv)
        cv = crossval.crossval(dig, run)
        checks.append(_check("crossval", cv.get("ok"), **{k: v for k, v in cv.items() if k != "ok"}))

    # 3. completeness
    gaps = {b: lg.gaps for b, lg in logs.items() if lg is not None}
    missing = [b for b, lg in logs.items() if lg is None]
    drops = {}
    seq_ok = True
    if run is not None and run.end is not None:
        drops = {"drop_s": int(run.end.get("drop_s", 0)), "drop_e": int(run.end.get("drop_e", 0))}
        seqs = [s[0] for s in run.samples]
        seq_ok = len(seqs) > 0 and all(b - a == 1 for a, b in zip(seqs, seqs[1:]))
    pe14 = None
    mono = None
    if dig is not None:
        ch = dig.find("PE14", "RUN")
        pe14 = int(len(dig.pulses(ch)[0])) if ch else 0
        mono = bool(np.all(np.diff(dig.t) >= 0))
    ok3 = (not missing and all(len(g) == 0 for g in gaps.values()) and all(v == 0 for v in drops.values())
           and seq_ok and (dig is None or (pe14 == 1 and mono)))
    checks.append(_check("complete", ok3, missing_logs=missing,
                         line_gaps={b: g[:5] for b, g in gaps.items() if g}, firmware_drops=drops,
                         seq_consecutive=seq_ok, pe14_pulses=pe14, capture_monotonic=mono))

    # 4. configuration
    problems = []
    reset_boards = set(meta.get("reset_boards", []))
    for b, lg in logs.items():
        if lg is None or not lg.boots:
            problems.append(f"{b}: no BOOT line")
            continue
        boot = lg.boots[0] if b in reset_boards else lg.boots[-1]
        if boot.get("stack") != meta.get("stack"):
            problems.append(f"{b}: stack {boot.get('stack')} != {meta.get('stack')}")
        if boot.get("cfg") != meta.get("config"):
            problems.append(f"{b}: cfg {boot.get('cfg')} != {meta.get('config')}")
        if meta.get("git") and boot.get("git") != meta.get("git"):
            problems.append(f"{b}: git {boot.get('git')} != {meta.get('git')}")
        want_role = "master" if b == "master" else "slave"
        if boot.get("role") != want_role:
            problems.append(f"{b}: role {boot.get('role')}")
        if b in SLAVE_INDEX and boot.get("self") != str(SLAVE_INDEX[b]):
            problems.append(f"{b}: self={boot.get('self')} (wrong firmware on this board?)")
        exp_uid = meta.get("uids", {}).get(b)
        if exp_uid and boot.get("uid") != exp_uid:
            problems.append(f"{b}: uid {boot.get('uid')} != {exp_uid} (boards swapped?)")
        if b == "master":
            r = lg.last_run
            if r is None:
                problems.append("master: no RUN_START")
            else:
                if r.start.get("exp") != meta.get("exp"):
                    problems.append(f"master: exp {r.start.get('exp')} != {meta.get('exp')}")
                if r.start.get("params") != meta.get("params_str", "-"):
                    problems.append(f"master: params {r.start.get('params')} != {meta.get('params_str')}")
                if r.start.get("target") != meta.get("target_str", "-"):
                    problems.append(f"master: target {r.start.get('target')} != {meta.get('target_str')}")
        elif b not in reset_boards:
            r = lg.last_run
            if r is None:
                problems.append(f"{b}: no RUN_START")
            else:
                if r.start.get("id_ok") != "1":
                    problems.append(f"{b}: id_ok={r.start.get('id_ok')}")
                want = meta.get("slave_params_str", {}).get(b)
                if want is not None and r.start.get("params") != want:
                    problems.append(f"{b}: params {r.start.get('params')} != {want}")
        if lg.errors:
            problems.append(f"{b}: ERR lines {lg.errors[:3]}")
    checks.append(_check("config", not problems, problems=problems))

    out = {"run_dir": str(d), "ok": all(c["ok"] for c in checks), "capped": capped, "checks": checks}
    (d / "validation.json").write_text(json.dumps(out, indent=2, default=str))
    return out


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("run_dir")
    ap.add_argument("--no-capture", action="store_true", help="accept a run without Saleae capture")
    a = ap.parse_args(argv)
    out = validate(a.run_dir, require_capture=not a.no_capture)
    for c in out["checks"]:
        print(f"{'OK  ' if c['ok'] else 'FAIL'} {c['name']}: " + json.dumps({k: v for k, v in c.items() if k not in ('name', 'ok')}, default=str))
    print("VALID" + (" (capped)" if out["capped"] else "") if out["ok"] else "INVALID")
    return 0 if out["ok"] else 1


if __name__ == "__main__":
    sys.exit(main())
