#!/usr/bin/env python3
"""Latency statistics (plan 4.1, 4.2) from the DWT samples of master logs.

R = t_recv - t_send of PASS samples, per slave and workload; warm-up samples
(before WARMUP_END) and, optionally, samples in the first --boot-s seconds
after boot are excluded. Also: delivery ratio with Wilson interval, corrupt
deliveries, late/duplicate responses, goodput.

    dwt_stats.py run_dir/master.log [more logs...] [--json out.json]
"""
from __future__ import annotations

import argparse
import json
import sys

import numpy as np

import parse_log
import stats

W2_LEN = 997


def run_stats(run: parse_log.Run, boot_s: float = 0.0) -> list[dict]:
    df = run.samples_df(measured_only=True)
    if boot_s > 0 and not df.empty:
        df = df[df["t_send"] >= boot_s * parse_log.CPU_HZ]
    out = []
    for (slave, work), g in df.groupby(["slave", "work"]):
        ok = g[g["status"] == 0]
        n = len(g)
        k = len(ok)
        d = stats.describe(ok["rtt_us"].to_numpy())
        span_s = (g["t_recv"].max() - g["t_send"].min()) / parse_log.CPU_HZ if n else 0.0
        useful = k * (1 if work == 1 else W2_LEN) * 2      # request + response bytes
        d.update({
            "exp": run.start.get("exp"), "slave": parse_log.SLAVE_NAMES.get(int(slave), str(slave)),
            "work": f"W{int(work)}", "requests": n, "pass": k,
            "timeout": int((g["status"] == 1).sum()), "corrupt": int((g["status"] == 2).sum()),
            "send_err": int((g["status"] == 3).sum()),
            "delivery_ratio": k / n if n else float("nan"),
            "delivery_ci": stats.wilson(k, n),
            "goodput_Bps": useful / span_s if span_s > 0 else float("nan"),
            "late": sum(1 for lt in run.late if lt[0] == slave),
        })
        out.append(d)
    return out


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("logs", nargs="+")
    ap.add_argument("--boot-s", type=float, default=60.0, help="exclude samples sent in the first N s after boot")
    ap.add_argument("--json")
    a = ap.parse_args(argv)
    rows = []
    for p in a.logs:
        log = parse_log.parse_file(p)
        for r in log.runs:
            for d in run_stats(r, a.boot_s):
                d["log"] = p
                rows.append(d)
    keys = ["log", "exp", "slave", "work", "N", "P50", "mean", "P99", "P99.9", "max", "CoV", "tail_ratio", "delivery_ratio", "corrupt"]
    print("\t".join(keys))
    for d in rows:
        print("\t".join(f"{d.get(k):.4g}" if isinstance(d.get(k), float) else str(d.get(k)) for k in keys))
    if a.json:
        with open(a.json, "w") as f:
            json.dump(rows, f, indent=2, default=lambda o: o.item() if isinstance(o, np.generic) else str(o))
    return 0


if __name__ == "__main__":
    sys.exit(main())
