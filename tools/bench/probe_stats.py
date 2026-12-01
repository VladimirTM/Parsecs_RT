#!/usr/bin/env python3
"""Task timing from the GPIO probes (plan 4.1, style of Table 4-5 of the
CMC 2025 article): per channel, execution time ET (high time) WCET/AET/MET
and sigma, period T (rising to rising) with its jitter, and U = ET/T.

    probe_stats.py capture/digital.csv [--channels PE8,PE9,PE10,PE15] [--window PE14]
"""
from __future__ import annotations

import argparse
import json
import sys

import numpy as np

from saleae_csv import Digital


def channel_stats(dig: Digital, ch: str, t0=None, t1=None) -> dict:
    s, w = dig.pulses(ch, t0, t1)
    if len(w) == 0:
        return {"channel": ch, "N": 0}
    per = np.diff(s)
    span = (t1 if t1 is not None else dig.t[-1]) - (t0 if t0 is not None else dig.t[0])
    out = {
        "channel": ch, "N": int(len(w)),
        "WCET_us": float(w.max() * 1e6), "AET_us": float(w.mean() * 1e6), "MET_us": float(w.min() * 1e6),
        "ET_std_us": float(w.std(ddof=1) * 1e6) if len(w) > 1 else 0.0,
        "U": float(w.sum() / span) if span > 0 else float("nan"),
    }
    if len(per):
        out.update({
            "T_mean_us": float(per.mean() * 1e6), "T_min_us": float(per.min() * 1e6), "T_max_us": float(per.max() * 1e6),
            "T_std_us": float(per.std(ddof=1) * 1e6) if len(per) > 1 else 0.0,
            "T_jitter_us": float((per.max() - per.min()) * 1e6),
        })
    return out


def run_window(dig: Digital, marker: str | None):
    if marker is None or dig.find(marker) is None:
        return None, None
    s, w = dig.pulses(dig.find(marker))
    if len(s) != 1:
        return None, None
    return float(s[0]), float(s[0] + w[0])


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("csv")
    ap.add_argument("--channels", help="comma-separated (default: all but SCL/SDA)")
    ap.add_argument("--window", default="PE14", help="run-marker channel bounding the statistics")
    ap.add_argument("--json")
    a = ap.parse_args(argv)
    dig = Digital.load(a.csv)
    chs = a.channels.split(",") if a.channels else [c for c in dig.channels if c.upper() not in ("SCL", "SDA")]
    t0, t1 = run_window(dig, a.window)
    rows = [channel_stats(dig, c, t0, t1) for c in chs if c in dig.channels]
    total_u = sum(r.get("U", 0) for r in rows if r.get("N"))
    for r in rows:
        print(json.dumps(r))
    print(json.dumps({"U_total_listed": total_u}))
    if a.json:
        json.dump({"window": [t0, t1], "channels": rows, "U_total_listed": total_u}, open(a.json, "w"), indent=2)
    return 0


if __name__ == "__main__":
    sys.exit(main())
