#!/usr/bin/env python3
"""Bus statistics (plan 4.1 "on the wire", 4.3 efficiency) from the Saleae
I2C analyser table: transaction duration (START to STOP, repeated STARTs
inside), gaps between transactions, bytes on the wire (address + data),
NACKs, bus occupancy; clock stretching from the SCL channel of the digital
export (SCL low longer than --stretch-us, bus holds above --hold-ms excluded).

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
    span = tr[-1]["t1"] - tr[0]["t0"]
    wire = int(sum(t["bytes"] for t in tr))
    out = {
        "transactions": len(tr), "span_s": span, "wire_bytes": wire,
        "nack_addr": int(sum(t["nack"] for t in tr)),
        "duration_us": stats.describe(dur * 1e6), "gap_us": stats.describe(gaps * 1e6) if len(gaps) else {},
        "occupancy": float(dur.sum() / span) if span > 0 else float("nan"),
    }
    if useful_bytes:
        out["efficiency"] = useful_bytes / wire
    return out


def stretching(dig: Digital, scl="SCL", stretch_us=3.0, hold_ms=1.0) -> dict:
    ch = dig.find(scl, "PIN_TASK_A")
    if ch is None:
        return {}
    _, w = dig.low_periods(ch)
    w = w * 1e6
    s = w[(w > stretch_us) & (w < hold_ms * 1000)]
    return {"scl_low_events": int(len(s)), "stretch_total_us": float(s.sum()),
            "stretch_max_us": float(s.max()) if len(s) else 0.0, "holds": int((w >= hold_ms * 1000).sum())}


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("i2c_csv")
    ap.add_argument("--digital")
    ap.add_argument("--useful-bytes", type=int)
    ap.add_argument("--json")
    a = ap.parse_args(argv)
    out = bus_stats(load_i2c_table(a.i2c_csv), a.useful_bytes)
    if a.digital:
        out["stretching"] = stretching(Digital.load(a.digital))
    print(json.dumps(out, indent=2, default=float))
    if a.json:
        json.dump(out, open(a.json, "w"), indent=2, default=float)
    return 0


if __name__ == "__main__":
    sys.exit(main())
