#!/usr/bin/env python3
"""Figures of plan 6.2 from run directories (one curve per run label):
ECDF of R on a log axis, complementary ECDF on log-log axes, R per
transaction (style of Fig. 9 of the CMC 2025 article) and task period /
execution time from the probes (style of Fig. 7).

    figures.py --out figs label1=run_dir1 label2=run_dir2 ...
"""
from __future__ import annotations

import argparse
import sys
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt  # noqa: E402
import numpy as np  # noqa: E402

import parse_log  # noqa: E402
import stats  # noqa: E402
from saleae_csv import Digital, find_digital_csv  # noqa: E402


def load_rtt(run_dir: Path, slave=None):
    log = parse_log.parse_file(Path(run_dir) / "master.log")
    df = log.last_run.samples_df()
    df = df[df["status"] == 0]
    if slave is not None:
        df = df[df["slave"] == slave]
    return df


def ecdf_figure(series: dict, out: Path):
    fig, ax = plt.subplots(1, 2, figsize=(10, 4))
    for label, x in series.items():
        xs, f = stats.ecdf(x)
        ax[0].step(xs, f, where="post", label=label)
        xs, c = stats.ccdf(x)
        ax[1].step(xs, c, where="post", label=label)
    ax[0].set_xscale("log")
    ax[0].set_xlabel("R [µs]")
    ax[0].set_ylabel("F(R)")
    ax[1].set_xscale("log")
    ax[1].set_yscale("log")
    ax[1].set_xlabel("R [µs]")
    ax[1].set_ylabel("1 - F(R)")
    for a in ax:
        a.grid(True, which="both", alpha=0.3)
        a.legend()
    fig.tight_layout()
    fig.savefig(out)
    plt.close(fig)


def per_transaction_figure(series: dict, out: Path):
    fig, ax = plt.subplots(figsize=(10, 3.5))
    for label, x in series.items():
        ax.plot(np.arange(len(x)), np.asarray(x) / 1000.0, ".", ms=2, label=label)
    ax.set_xlabel("transaction")
    ax.set_ylabel("R [ms]")
    ax.grid(True, alpha=0.3)
    ax.legend()
    fig.tight_layout()
    fig.savefig(out)
    plt.close(fig)


def task_figure(run_dir: Path, out: Path, channels=("PE8", "PE9", "PE10", "PE15")):
    csv = find_digital_csv(Path(run_dir) / "capture")
    if csv is None:
        return False
    dig = Digital.load(csv)
    fig, ax = plt.subplots(2, 1, figsize=(10, 5), sharex=True)
    for ch in channels:
        if dig.find(ch) is None:
            continue
        s, w = dig.pulses(dig.find(ch))
        if len(s) < 2:
            continue
        ax[0].plot(s[1:], np.diff(s) * 1e3, ".", ms=2, label=ch)
        ax[1].plot(s, w * 1e6, ".", ms=2, label=ch)
    ax[0].set_ylabel("period [ms]")
    ax[1].set_ylabel("execution [µs]")
    ax[1].set_xlabel("t [s]")
    for a in ax:
        a.grid(True, alpha=0.3)
        a.legend()
    fig.tight_layout()
    fig.savefig(out)
    plt.close(fig)
    return True


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("runs", nargs="+", help="label=run_dir")
    ap.add_argument("--out", default="figs")
    ap.add_argument("--slave", type=int, help="0 comm, 1 mobility (default: both)")
    a = ap.parse_args(argv)
    out = Path(a.out)
    out.mkdir(parents=True, exist_ok=True)
    series = {}
    for item in a.runs:
        label, d = item.split("=", 1)
        series[label] = load_rtt(Path(d), a.slave)["rtt_us"].to_numpy()
        task_figure(Path(d), out / f"tasks_{label}.png")
    ecdf_figure(series, out / "ecdf_R.png")
    per_transaction_figure(series, out / "per_transaction_R.png")
    print(f"figures in {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
