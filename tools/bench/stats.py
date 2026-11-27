"""Statistics of plan section 6 (descriptive, inferential, time series).

All resampling uses a fixed seed (default 20261127) so every figure and
table is reproducible.
"""
from __future__ import annotations

import math

import numpy as np
from scipy import signal, stats as st

SEED = 20261127


# ------------------------------------------------------------------ 4.1 / 6.2
def describe(x) -> dict:
    """Latency statistics of plan 4.1 (x in any time unit)."""
    x = np.asarray(x, dtype=float)
    x = x[np.isfinite(x)]
    n = len(x)
    if n == 0:
        return {"N": 0}
    p = np.percentile(x, [1, 25, 50, 75, 99, 99.9])
    mean = float(x.mean())
    sd = float(x.std(ddof=1)) if n > 1 else 0.0
    return {
        "N": n, "min": float(x.min()), "P1": p[0], "P50": p[2], "mean": mean, "P99": p[4],
        "P99.9": p[5], "max": float(x.max()), "std": sd, "CoV": sd / mean if mean else math.nan,
        "IQR": p[3] - p[1], "jitter_abs": float(x.max() - x.min()), "jitter_tail": p[5] - p[2],
        "tail_ratio": p[5] / p[2] if p[2] else math.nan,
        # number of observations above P99 / P99.9 (how much the tail estimate rests on)
        "n_above_P99": int((x > p[4]).sum()), "n_above_P99.9": int((x > p[5]).sum()),
    }


def ecdf(x):
    x = np.sort(np.asarray(x, dtype=float))
    return x, np.arange(1, len(x) + 1) / len(x)


def ccdf(x):
    xs, f = ecdf(x)
    return xs, 1.0 - f + 1.0 / len(xs)   # never 0, for log axes


def activation_jitter(cycle_starts, nominal=None) -> dict:
    """Deviation of the cycle period from the nominal one (median if None)."""
    d = np.diff(np.asarray(cycle_starts, dtype=float))
    if len(d) == 0:
        return {"N": 0}
    nom = float(np.median(d)) if nominal is None else nominal
    dev = d - nom
    return {"N": len(d), "nominal": nom, "max_abs_dev": float(np.abs(dev).max()),
            "std_dev": float(dev.std(ddof=1)) if len(d) > 1 else 0.0,
            "min_period": float(d.min()), "max_period": float(d.max())}


# ------------------------------------------------------------------- 6.3
def default_block(n: int) -> int:
    return max(1, int(round(n ** (1 / 3))))


def _block_resample_idx(n, block, rng):
    nb = int(math.ceil(n / block))
    starts = rng.integers(0, n - block + 1, size=nb)
    idx = (starts[:, None] + np.arange(block)[None, :]).ravel()[:n]
    return idx


def block_bootstrap(x, stat, n_boot=10000, block=None, alpha=0.05, seed=SEED):
    """Moving-block bootstrap CI of stat(x). Returns (estimate, lo, hi)."""
    x = np.asarray(x, dtype=float)
    block = block or default_block(len(x))
    rng = np.random.default_rng(seed)
    est = stat(x)
    reps = np.empty(n_boot)
    for i in range(n_boot):
        reps[i] = stat(x[_block_resample_idx(len(x), block, rng)])
    lo, hi = np.percentile(reps, [100 * alpha / 2, 100 * (1 - alpha / 2)])
    return float(est), float(lo), float(hi)


def block_bootstrap_diff(a, b, stat, n_boot=10000, block=None, alpha=0.05, seed=SEED):
    """CI of stat(a) - stat(b), blocks resampled independently in each series."""
    a = np.asarray(a, dtype=float)
    b = np.asarray(b, dtype=float)
    ba = block or default_block(len(a))
    bb = block or default_block(len(b))
    rng = np.random.default_rng(seed)
    est = stat(a) - stat(b)
    reps = np.empty(n_boot)
    for i in range(n_boot):
        reps[i] = stat(a[_block_resample_idx(len(a), ba, rng)]) - stat(b[_block_resample_idx(len(b), bb, rng)])
    lo, hi = np.percentile(reps, [100 * alpha / 2, 100 * (1 - alpha / 2)])
    return float(est), float(lo), float(hi)


def cov(x):
    x = np.asarray(x, dtype=float)
    return float(x.std(ddof=1) / x.mean())


def pctl(q):
    return lambda x: float(np.percentile(x, q))


def tail_ratio(x):
    return float(np.percentile(x, 99.9) / np.percentile(x, 50))


def brown_forsythe(a, b) -> dict:
    r = st.levene(a, b, center="median")
    return {"W": float(r.statistic), "p": float(r.pvalue)}


def cliffs_delta(a, b) -> float:
    """P(A > B) - P(A < B), O((n+m) log m)."""
    a = np.asarray(a, dtype=float)
    b = np.sort(np.asarray(b, dtype=float))
    lt = np.searchsorted(b, a, side="left")     # b < a
    le = np.searchsorted(b, a, side="right")    # b <= a
    gt = len(b) - le                            # b > a
    return float((lt.sum() - gt.sum()) / (len(a) * len(b)))


def cliff_magnitude(d: float) -> str:
    d = abs(d)
    return "negligible" if d < 0.147 else "small" if d < 0.33 else "medium" if d < 0.474 else "large"


def mann_whitney(a, b) -> dict:
    r = st.mannwhitneyu(a, b, alternative="two-sided")
    d = cliffs_delta(a, b)
    return {"U": float(r.statistic), "p": float(r.pvalue), "cliffs_delta": d, "magnitude": cliff_magnitude(d)}


def wilson(k: int, n: int, alpha=0.05):
    if n == 0:
        return (math.nan, math.nan)
    z = st.norm.ppf(1 - alpha / 2)
    p = k / n
    den = 1 + z * z / n
    c = (p + z * z / (2 * n)) / den
    h = z * math.sqrt(p * (1 - p) / n + z * z / (4 * n * n)) / den
    return (max(0.0, c - h), min(1.0, c + h))


def holm(pvals, alpha=0.05):
    """Holm step-down: returns (adjusted p-values, reject flags) in input order."""
    p = np.asarray(pvals, dtype=float)
    m = len(p)
    order = np.argsort(p)
    adj = np.empty(m)
    run = 0.0
    for rank, i in enumerate(order):
        run = max(run, (m - rank) * p[i])
        adj[i] = min(1.0, run)
    return adj, adj <= alpha


# ------------------------------------------------------------------- 6.4
def acf(x, nlags=50):
    x = np.asarray(x, dtype=float) - np.mean(x)
    n = len(x)
    den = float(np.dot(x, x))
    return np.array([1.0] + [float(np.dot(x[:-k], x[k:]) / den) for k in range(1, min(nlags, n - 1) + 1)])


def welch_psd(x, fs, nperseg=None):
    x = np.asarray(x, dtype=float)
    nperseg = nperseg or min(len(x), 1024)
    return signal.welch(x - x.mean(), fs=fs, nperseg=nperseg)


def dominant_period(x, fs):
    f, p = welch_psd(x, fs)
    k = np.argmax(p[1:]) + 1
    return 1.0 / f[k]


def resample_uniform(t, x, fs):
    """Linear interpolation of an irregular series (e.g. RTT at t_send) onto a uniform grid."""
    t = np.asarray(t, dtype=float)
    grid = np.arange(t[0], t[-1], 1.0 / fs)
    return grid, np.interp(grid, t, np.asarray(x, dtype=float))


def windows(t, x, window_s=60.0):
    """P50/P99 per window (stationarity check)."""
    t = np.asarray(t, dtype=float)
    x = np.asarray(x, dtype=float)
    out = []
    w0 = t[0]
    while w0 < t[-1]:
        k = (t >= w0) & (t < w0 + window_s)
        if k.sum() > 0:
            out.append({"t0": w0, "N": int(k.sum()), "P50": float(np.percentile(x[k], 50)),
                        "P99": float(np.percentile(x[k], 99)), "max": float(x[k].max())})
        w0 += window_s
    return out


def drift(win) -> dict:
    """Spearman trend of the window medians and P99 (|rho| large + small p = drift)."""
    if len(win) < 3:
        return {"rho_P50": math.nan, "p_P50": math.nan, "rho_P99": math.nan, "p_P99": math.nan}
    i = np.arange(len(win))
    r50 = st.spearmanr(i, [w["P50"] for w in win])
    r99 = st.spearmanr(i, [w["P99"] for w in win])
    return {"rho_P50": float(r50.statistic), "p_P50": float(r50.pvalue),
            "rho_P99": float(r99.statistic), "p_P99": float(r99.pvalue)}
