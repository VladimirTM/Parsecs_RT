#!/usr/bin/env python3
"""Parser of the bench log lines written by bench/common (format in
bench/README.md, "Log format").

Each bench line is "@<line> <TYPE> <fields>"; the line number restarts at 0 on
every boot. Other text on the port (stack logs, heartbeat) is kept separately
and ignored by the statistics.

CLI:  parse_log.py master.log --samples samples.csv --events events.csv
"""
from __future__ import annotations

import argparse
import re
import shlex
import sys
from dataclasses import dataclass, field
from pathlib import Path

import pandas as pd

CPU_HZ = 168_000_000
LINE_RE = re.compile(r"@(\d+) ([A-Z_]+)(?: (.*))?$")
STATUS_NAMES = {0: "PASS", 1: "TIMEOUT", 2: "CORRUPT", 3: "SEND_ERR"}
SLAVE_NAMES = {0: "comm", 1: "mobility", 2: "pm"}


def kv(text: str) -> dict:
    """key=value fields; values may be double-quoted."""
    out = {}
    try:
        parts = shlex.split(text or "")
    except ValueError:
        parts = (text or "").split()
    for p in parts:
        if "=" in p:
            k, v = p.split("=", 1)
            out[k] = v
    return out


def kv_list(text: str) -> dict:
    """Comma-separated key=value list from RUN params/target ("-" = empty)."""
    if not text or text == "-":
        return {}
    out = {}
    for item in text.split(","):
        if "=" in item:
            k, v = item.split("=", 1)
            out[k] = v
    return out


@dataclass
class Run:
    start: dict
    start_boot: int
    warm_end: dict | None = None
    end: dict | None = None
    samples: list = field(default_factory=list)
    events: list = field(default_factory=list)
    late: list = field(default_factory=list)
    counters: list = field(default_factory=list)
    res: list = field(default_factory=list)
    stat: list = field(default_factory=list)

    @property
    def params(self) -> dict:
        return kv_list(self.start.get("params", "-"))

    @property
    def target(self) -> dict:
        return kv_list(self.start.get("target", "-"))

    def samples_df(self, measured_only: bool = True) -> pd.DataFrame:
        cols = ["seq", "slave", "work", "status", "t_send", "t_recv"]
        df = pd.DataFrame(self.samples, columns=cols)
        if df.empty:
            df = pd.DataFrame(columns=cols + ["rtt_us", "warm"])
            return df
        df["rtt_us"] = (df["t_recv"] - df["t_send"]) / (CPU_HZ / 1e6)
        warm_seq = int(self.warm_end["seq"]) if self.warm_end else None
        df["warm"] = df["seq"] < warm_seq if warm_seq is not None else True
        if measured_only:
            df = df[~df["warm"]].reset_index(drop=True)
        return df

    def events_df(self) -> pd.DataFrame:
        return pd.DataFrame(self.events, columns=["type", "t", "arg"])


@dataclass
class Log:
    boots: list = field(default_factory=list)      # dicts from BOOT lines
    runs: list = field(default_factory=list)
    lines: list = field(default_factory=list)      # (boot_index, line_no, type, rest)
    other: list = field(default_factory=list)      # non-bench text
    errors: list = field(default_factory=list)     # ERR lines
    status: list = field(default_factory=list)
    gaps: list = field(default_factory=list)       # (boot_index, expected, got)

    @property
    def last_run(self) -> Run | None:
        return self.runs[-1] if self.runs else None


def parse_text(text: str) -> Log:
    log = Log()
    boot = -1
    expect = None
    run: Run | None = None
    for raw in text.splitlines():
        raw = raw.rstrip("\r")
        i = raw.find("@")
        m = LINE_RE.match(raw[i:]) if i >= 0 else None
        if not m:
            if raw.strip():
                log.other.append(raw)
            continue
        no, typ, rest = int(m.group(1)), m.group(2), m.group(3) or ""
        if no == 0 or boot < 0 or (expect is not None and no < expect):
            # line counter restarted: the board rebooted (also when its @0 BOOT was missed)
            boot += 1
            expect = None
            if run is not None and run.end is None:
                run = None      # a reset interrupted the run (E5 on mobility)
        if expect is not None and no != expect:
            log.gaps.append((boot, expect, no))
        expect = no + 1
        log.lines.append((boot, no, typ, rest))
        if typ == "BOOT":
            log.boots.append(kv(rest))
        elif typ == "RUN_START":
            d = kv(rest)
            run = Run(start=d, start_boot=boot)
            log.runs.append(run)
        elif typ == "ERR":
            log.errors.append(rest)
        elif typ == "STATUS":
            log.status.append(kv(rest))
        elif run is None:
            continue
        elif typ == "WARMUP_END":
            run.warm_end = kv(rest)
        elif typ == "RUN_END":
            run.end = kv(rest)
        elif typ == "S":
            f = rest.split()
            if len(f) == 6:
                run.samples.append(tuple(int(x) for x in f))
        elif typ == "F":
            f = rest.split()
            if len(f) == 3:
                run.events.append((f[0], int(f[1]), int(f[2])))
        elif typ == "L":
            f = rest.split()
            if len(f) == 3:
                run.late.append(tuple(int(x) for x in f))
        elif typ == "C":
            run.counters.append(kv(rest))
        elif typ == "RES":
            run.res.append(kv(rest))
        elif typ == "STAT":
            run.stat.append(kv(rest))
    return log


def parse_file(path) -> Log:
    return parse_text(Path(path).read_text(errors="replace"))


# Legacy demo logs (date_noi_*): "... rtt=114ms ... PASS/FAIL ... link=UP retx=0 dropped=0"
LEGACY_RTT_RE = re.compile(r"rtt=(\d+)ms")


def parse_legacy_rtt(path) -> pd.DataFrame:
    rows = []
    for line in Path(path).read_text(errors="replace").splitlines():
        m = LEGACY_RTT_RE.search(line)
        if m:
            rows.append({"rtt_ms": int(m.group(1)),
                         "pass": "PASS" in line, "fail": "FAIL" in line, "line": line.strip()})
    return pd.DataFrame(rows, columns=["rtt_ms", "pass", "fail", "line"])


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("log")
    ap.add_argument("--samples", help="write the samples of the last run (CSV)")
    ap.add_argument("--events", help="write the fault events of the last run (CSV)")
    ap.add_argument("--all", action="store_true", help="include warm-up samples")
    a = ap.parse_args(argv)
    log = parse_file(a.log)
    print(f"boots={len(log.boots)} runs={len(log.runs)} bench_lines={len(log.lines)} gaps={len(log.gaps)} errors={len(log.errors)}")
    for i, r in enumerate(log.runs):
        print(f"run {i}: exp={r.start.get('exp')} samples={len(r.samples)} events={len(r.events)} end={r.end}")
    r = log.last_run
    if r is not None and a.samples:
        r.samples_df(measured_only=not a.all).to_csv(a.samples, index=False)
    if r is not None and a.events:
        r.events_df().to_csv(a.events, index=False)
    return 0


if __name__ == "__main__":
    sys.exit(main())
