#!/usr/bin/env python3
"""Cross-validation of the two time measurements (plan 3.3.3): the DWT RTT of
every sample against the width of its PE7 pulse in the Saleae capture.
Requirement: |RTT_DWT - PE7| < 1 us for every common sample.

Pulses inside the PE14 window are matched to the samples of the run in order
(warm-up included: every request raises PE7 once). If the counts differ the
offset with the smallest median difference (|offset| <= 5) is used and the
mismatch is reported.

Legacy mode (--legacy-log) for the demo captures (date_noi_*): compares the
PE7 pulses with the "rtt=<ms>" values of the master log (1 ms resolution).

    crossval.py capture/digital.csv master.log
    crossval.py digital.csv --legacy-log master_log.txt --rtt-channel PIN_SWITCH
"""
from __future__ import annotations

import argparse
import json
import sys

import numpy as np

import parse_log
from saleae_csv import Digital

RTT_NAMES = ("PE7", "RTT", "PIN_SWITCH", "Channel 2")
RUN_NAMES = ("PE14", "RUN")


def match(dwt_us, pulse_us, max_offset=5):
    dwt_us = np.asarray(dwt_us, dtype=float)
    pulse_us = np.asarray(pulse_us, dtype=float)
    best = None
    for off in range(-max_offset, max_offset + 1):
        a = dwt_us[max(0, off):]
        b = pulse_us[max(0, -off):]
        n = min(len(a), len(b))
        if n == 0:
            continue
        d = np.abs(a[:n] - b[:n])
        cand = (float(np.median(d)), off, d)
        if best is None or cand[0] < best[0]:
            best = cand
    return best


def crossval(dig: Digital, run: parse_log.Run, rtt_ch=None, run_ch=None, limit_us=1.0) -> dict:
    rtt_ch = rtt_ch or dig.find(*RTT_NAMES)
    run_ch = run_ch or dig.find(*RUN_NAMES)
    if rtt_ch is None:
        return {"ok": False, "reason": "no RTT (PE7) channel in the capture"}
    t0 = t1 = None
    if run_ch is not None:
        s, w = dig.pulses(run_ch)
        if len(s) == 1:
            t0, t1 = float(s[0]), float(s[0] + w[0])
    _, widths = dig.pulses(rtt_ch, t0, t1)
    df = run.samples_df(measured_only=False).sort_values("t_send")
    dwt = df["rtt_us"].to_numpy()
    if len(widths) == 0 or len(dwt) == 0:
        return {"ok": False, "reason": f"pulses={len(widths)} samples={len(dwt)}"}
    med, off, d = match(dwt, widths * 1e6)
    out = {"samples": int(len(dwt)), "pulses": int(len(widths)), "pairs": int(len(d)), "offset": off,
           "max_diff_us": float(d.max()), "p99_diff_us": float(np.percentile(d, 99)),
           "median_diff_us": med, "limit_us": limit_us}
    out["ok"] = bool(out["max_diff_us"] < limit_us and off == 0 and len(widths) == len(dwt))
    if not out["ok"]:
        out["reason"] = ("diff above limit" if out["max_diff_us"] >= limit_us else "pulse/sample count mismatch")
    return out


def legacy(dig: Digital, log_path, rtt_ch=None) -> dict:
    rtt_ch = rtt_ch or dig.find(*RTT_NAMES)
    _, w = dig.pulses(rtt_ch)
    w_ms = w * 1e3
    lg = parse_log.parse_legacy_rtt(log_path)
    out = {"channel": rtt_ch, "pulses": int(len(w)),
           "pulse_ms": {"min": float(w_ms.min()), "median": float(np.median(w_ms)), "max": float(w_ms.max())},
           "log_rtt": int(len(lg))}
    if len(lg):
        med, off, d = match(lg["rtt_ms"].to_numpy(), w_ms, max_offset=10)
        out.update({"pairs": int(len(d)), "offset": off, "max_diff_ms": float(d.max()),
                    "log_rtt_values": sorted(set(int(v) for v in lg["rtt_ms"]))})
        out["ok"] = bool(out["max_diff_ms"] < 1.0)
    return out


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("digital_csv")
    ap.add_argument("master_log", nargs="?")
    ap.add_argument("--legacy-log")
    ap.add_argument("--rtt-channel")
    ap.add_argument("--run-channel")
    a = ap.parse_args(argv)
    dig = Digital.load(a.digital_csv)
    if a.legacy_log:
        out = legacy(dig, a.legacy_log, a.rtt_channel)
    else:
        run = parse_log.parse_file(a.master_log).last_run
        out = crossval(dig, run, a.rtt_channel, a.run_channel) if run else {"ok": False, "reason": "no run in log"}
    print(json.dumps(out, indent=2))
    return 0 if out.get("ok", True) else 1


if __name__ == "__main__":
    sys.exit(main())
