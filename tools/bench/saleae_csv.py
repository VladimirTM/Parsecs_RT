"""Loaders for Saleae Logic 2 exports.

Digital export (File > Export Data > CSV, or logic2-automation
export_raw_data_csv): first column "Time [s]", then one column per channel
(named as in the capture, e.g. "PE7", or "Channel 2"), one row per change.
I2C analyser table export: columns name, type, start_time, duration, ack,
address, read, data (Logic 2.3+).
"""
from __future__ import annotations

from pathlib import Path

import numpy as np
import pandas as pd


class Digital:
    def __init__(self, df: pd.DataFrame):
        tcol = df.columns[0]
        self.t = df[tcol].to_numpy(dtype=float)
        self.channels = {c.strip(): df[c].to_numpy(dtype=np.int8) for c in df.columns[1:]}

    @classmethod
    def load(cls, path) -> "Digital":
        return cls(pd.read_csv(path))

    def find(self, *names: str) -> str | None:
        for n in names:
            if n in self.channels:
                return n
        low = {k.lower(): k for k in self.channels}
        for n in names:
            if n.lower() in low:
                return low[n.lower()]
        return None

    def edges(self, ch: str):
        """(rising_times, falling_times) of a channel."""
        v = self.channels[ch]
        d = np.diff(v.astype(int))
        rise = self.t[1:][d > 0]
        fall = self.t[1:][d < 0]
        return rise, fall

    def pulses(self, ch: str, t0: float | None = None, t1: float | None = None):
        """High pulses as (start, width) arrays; a pulse open at the end is dropped."""
        rise, fall = self.edges(ch)
        # falling edges before the first rising edge (signal high at the start) are skipped below
        starts, widths = [], []
        j = 0
        for r in rise:
            while j < len(fall) and fall[j] <= r:
                j += 1
            if j == len(fall):
                break
            starts.append(r)
            widths.append(fall[j] - r)
            j += 1
        s, w = np.array(starts), np.array(widths)
        if t0 is not None:
            k = s >= t0
            s, w = s[k], w[k]
        if t1 is not None:
            k = (s + w) <= t1
            s, w = s[k], w[k]
        return s, w

    def low_periods(self, ch: str):
        """Low periods as (start, width)."""
        rise, fall = self.edges(ch)
        starts, widths = [], []
        j = 0
        for f in fall:
            while j < len(rise) and rise[j] <= f:
                j += 1
            if j == len(rise):
                break
            starts.append(f)
            widths.append(rise[j] - f)
        return np.array(starts), np.array(widths)


def load_i2c_table(path) -> pd.DataFrame:
    df = pd.read_csv(path)
    df.columns = [c.strip().lower() for c in df.columns]
    if "type" not in df.columns or "start_time" not in df.columns:
        raise ValueError(f"{path}: not a Logic 2 I2C table export (columns: {list(df.columns)})")
    df["type"] = df["type"].astype(str).str.strip().str.lower()
    if "duration" not in df.columns:
        df["duration"] = 0.0
    for c in ("ack", "read"):
        if c in df.columns:
            df[c] = df[c].astype(str).str.strip().str.lower().isin(["true", "1", "ack"])
    return df


def find_digital_csv(directory) -> Path | None:
    d = Path(directory)
    for name in ("digital.csv", "Digital.csv"):
        if (d / name).exists():
            return d / name
    cands = sorted(d.glob("*digital*.csv")) + sorted(d.glob("*.csv"))
    for c in cands:
        try:
            head = c.open().readline()
        except OSError:
            continue
        if head.lower().startswith("time"):
            return c
    return None
