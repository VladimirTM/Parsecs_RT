#!/usr/bin/env python3
"""Bus statistics (plan 4.1 "on the wire", 4.3 efficiency) from the Saleae
I2C analyser table: transaction duration (START to STOP, repeated STARTs
inside), gaps between transactions, bytes on the wire (address + data),
NACKs, bus occupancy.

Clock stretching: the analyser cannot tell who holds SCL low, and the master
itself keeps SCL low between bytes and before the repeated START (20-26 us
per PARSECS round in date_noi_7). So stretching is estimated as the excess
duration of a transaction over the median of transactions with the same
shape (same byte count and restarts): "excess" in bus_stats. From the SCL
channel, scl_low() reports the low-time distribution, the bus holds (low
>= --hold-ms) and the low periods above --scl-low-us outside the holds.

    wire_stats.py capture/i2c.csv [--digital capture/digital.csv] [--useful-bytes N]
"""
from __future__ import annotations

import argparse
import json
import sys

import numpy as np

import stats
from saleae_csv import Digital, load_i2c_table


def transactions(df):
    """List of dicts per START..STOP transaction."""
    out = []
    cur = None
    for row in df.itertuples(index=False):
        typ = row.type
        if typ == "start":
            if cur is None:
                cur = {"t0": row.start_time, "bytes": 0, "nack": 0, "addr": [], "restarts": 0}
            else:
                cur["restarts"] += 1
        elif cur is None:
            continue
        elif typ == "address":
            cur["bytes"] += 1
            cur["addr"].append(getattr(row, "address", None))
            if hasattr(row, "ack") and not row.ack:
                cur["nack"] += 1
        elif typ == "data":
            cur["bytes"] += 1
        elif typ == "stop":
            cur["t1"] = row.start_time + float(getattr(row, "duration", 0.0) or 0.0)
            out.append(cur)
            cur = None
    return out


def bus_stats(df, useful_bytes=None) -> dict:
    tr = transactions(df)
    if not tr:
        return {"transactions": 0}
    dur = np.array([t["t1"] - t["t0"] for t in tr])
    gaps = np.array([tr[i + 1]["t0"] - tr[i]["t1"] for i in range(len(tr) - 1)])
    shape = np.array([t["bytes"] * 16 + t["restarts"] for t in tr])
    excess = np.zeros_like(dur)
    for sh in np.unique(shape):
        k = shape == sh
        excess[k] = dur[k] - np.median(dur[k])
    span = tr[-1]["t1"] - tr[0]["t0"]
    wire = int(sum(t["bytes"] for t in tr))
    out = {
        "transactions": len(tr), "span_s": span, "wire_bytes": wire,
        "nack_addr": int(sum(t["nack"] for t in tr)),
        "duration_us": stats.describe(dur * 1e6), "gap_us": stats.describe(gaps * 1e6) if len(gaps) else {},
        "occupancy": float(dur.sum() / span) if span > 0 else float("nan"),
        "excess": {"over_1us": int((excess > 1e-6).sum()), "max_us": float(excess.max() * 1e6),
                   "total_us": float(excess[excess > 1e-6].sum() * 1e6)},
    }
    if useful_bytes:
        out["efficiency"] = useful_bytes / wire
    return out


def scl_low(dig: Digital, scl="SCL", above_us=30.0, hold_ms=1.0) -> dict:
    ch = dig.find(scl, "PIN_TASK_A")
    if ch is None:
        return {}
    _, w = dig.low_periods(ch)
    w = w * 1e6
    normal = w[w < hold_ms * 1000]
    s = normal[normal > above_us]
    p = np.percentile(normal, [50, 99, 99.9]) if len(normal) else [np.nan] * 3
    return {"low_P50_us": float(p[0]), "low_P99_us": float(p[1]), "low_P99.9_us": float(p[2]),
            "low_max_us": float(normal.max()) if len(normal) else 0.0,
            "above_threshold": int(len(s)), "threshold_us": above_us,
            "holds": int((w >= hold_ms * 1000).sum())}


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("i2c_csv")
    ap.add_argument("--digital")
    ap.add_argument("--useful-bytes", type=int)
    ap.add_argument("--scl-low-us", type=float, default=30.0)
    ap.add_argument("--json")
    a = ap.parse_args(argv)
    out = bus_stats(load_i2c_table(a.i2c_csv), a.useful_bytes)
    if a.digital:
        out["scl_low"] = scl_low(Digital.load(a.digital), above_us=a.scl_low_us)
    print(json.dumps(out, indent=2, default=float))
    if a.json:
        json.dump(out, open(a.json, "w"), indent=2, default=float)
    return 0


if __name__ == "__main__":
    sys.exit(main())
