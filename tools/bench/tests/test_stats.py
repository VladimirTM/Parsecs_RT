import math

import numpy as np
import pytest
from scipy import stats as st

import stats


def test_describe_recovers_normal():
    rng = np.random.default_rng(0)
    x = rng.normal(1000.0, 10.0, 200_000)
    d = stats.describe(x)
    assert d["N"] == 200_000
    assert d["P50"] == pytest.approx(1000.0, abs=0.2)
    assert d["mean"] == pytest.approx(1000.0, abs=0.1)
    assert d["std"] == pytest.approx(10.0, rel=0.01)
    assert d["CoV"] == pytest.approx(0.01, rel=0.01)
    assert d["P99"] == pytest.approx(1000 + 10 * st.norm.ppf(0.99), abs=0.3)
    assert d["P99.9"] == pytest.approx(1000 + 10 * st.norm.ppf(0.999), abs=0.6)
    assert d["IQR"] == pytest.approx(2 * 10 * st.norm.ppf(0.75), rel=0.01)
    assert d["jitter_abs"] == pytest.approx(d["max"] - d["min"])
    assert d["tail_ratio"] == pytest.approx(d["P99.9"] / d["P50"])
    assert d["n_above_P99"] == pytest.approx(2000, abs=2)


def test_describe_lognormal_tail():
    rng = np.random.default_rng(1)
    mu, sigma = math.log(500.0), 0.3
    x = rng.lognormal(mu, sigma, 300_000)
    d = stats.describe(x)
    assert d["P50"] == pytest.approx(500.0, rel=0.005)
    assert d["tail_ratio"] == pytest.approx(math.exp(sigma * st.norm.ppf(0.999)), rel=0.02)


def test_block_bootstrap_covers_truth_iid_and_ar1():
    rng = np.random.default_rng(2)
    hits_iid = hits_ar = 0
    for k in range(40):
        x = rng.normal(5.0, 1.0, 600)
        _, lo, hi = stats.block_bootstrap(x, np.mean, n_boot=600, seed=k)
        hits_iid += lo <= 5.0 <= hi
        e = rng.normal(0, 1, 600)
        y = np.empty(600)
        y[0] = e[0]
        for i in range(1, 600):
            y[i] = 0.6 * y[i - 1] + e[i]
        _, lo, hi = stats.block_bootstrap(y, np.mean, n_boot=600, block=20, seed=k)
        hits_ar += lo <= 0.0 <= hi
    assert hits_iid >= 34          # nominal 95 % of 40
    assert hits_ar >= 30           # blocks keep the autocorrelation; iid resampling would undercover


def test_bootstrap_diff_and_reproducible():
    rng = np.random.default_rng(3)
    a = rng.normal(10, 1, 2000)
    b = rng.normal(10, 2, 2000)
    e1 = stats.block_bootstrap_diff(a, b, stats.cov, n_boot=500)
    e2 = stats.block_bootstrap_diff(a, b, stats.cov, n_boot=500)
    assert e1 == e2
    est, lo, hi = e1
    assert lo < est < hi
    assert hi < 0                  # CoV(a) < CoV(b)
    assert est == pytest.approx(0.1 - 0.2, abs=0.01)


def test_cliffs_delta_matches_theory():
    rng = np.random.default_rng(4)
    a = rng.normal(0.5, 1, 4000)
    b = rng.normal(0.0, 1, 4000)
    p = st.norm.cdf(0.5 / math.sqrt(2))       # P(A > B)
    assert stats.cliffs_delta(a, b) == pytest.approx(2 * p - 1, abs=0.03)
    assert stats.cliffs_delta(b, a) == pytest.approx(-(2 * p - 1), abs=0.03)
    assert stats.cliffs_delta([1, 2, 3], [1, 2, 3]) == 0.0
    assert stats.cliffs_delta([5, 6], [1, 2]) == 1.0
    mw = stats.mann_whitney(a, b)
    assert mw["p"] < 1e-6 and mw["magnitude"] in ("small", "medium")


def test_brown_forsythe_and_holm():
    rng = np.random.default_rng(5)
    assert stats.brown_forsythe(rng.normal(0, 1, 500), rng.normal(0, 3, 500))["p"] < 1e-6
    assert stats.brown_forsythe(rng.normal(0, 1, 500), rng.normal(5, 1, 500))["p"] > 0.001
    adj, rej = stats.holm([0.01, 0.04, 0.03, 0.005])
    assert list(np.round(adj, 4)) == [0.03, 0.06, 0.06, 0.02]
    assert list(rej) == [True, False, False, True]


def test_wilson():
    lo, hi = stats.wilson(0, 10)
    assert lo == 0.0 and hi == pytest.approx(0.2775, abs=1e-3)
    lo, hi = stats.wilson(5000, 5000)
    assert hi == 1.0 and lo == pytest.approx(0.99923, abs=1e-4)
    lo, hi = stats.wilson(50, 100)
    assert lo == pytest.approx(0.4038, abs=1e-3) and hi == pytest.approx(0.5962, abs=1e-3)


def test_acf_welch_and_windows():
    rng = np.random.default_rng(6)
    e = rng.normal(0, 1, 20000)
    y = np.empty_like(e)
    y[0] = e[0]
    for i in range(1, len(e)):
        y[i] = 0.7 * y[i - 1] + e[i]
    r = stats.acf(y, 3)
    assert r[1] == pytest.approx(0.7, abs=0.03) and r[2] == pytest.approx(0.49, abs=0.04)
    # the ~41 s beat of PARSECS: RTT sampled every 0.24 s with a 41 s component
    t = np.arange(0, 600, 0.24)
    x = 114.1 + 0.05 * np.sin(2 * np.pi * t / 41.0) + rng.normal(0, 0.01, len(t))
    assert stats.dominant_period(x, fs=1 / 0.24) == pytest.approx(41.0, rel=0.1)
    # stationarity: a drift shows up in the window medians
    tt = np.arange(0, 600, 0.25)
    xd = 100 + tt * 0.01 + rng.normal(0, 0.1, len(tt))
    win = stats.windows(tt, xd, 60)
    assert len(win) == 10
    assert stats.drift(win)["rho_P50"] > 0.9
    flat = stats.windows(tt, 100 + rng.normal(0, 0.1, len(tt)), 60)
    assert abs(stats.drift(flat)["rho_P50"]) < 0.9


def test_activation_jitter():
    starts = np.cumsum(np.full(100, 0.832))
    starts[50:] += 0.001
    j = stats.activation_jitter(starts)
    assert j["nominal"] == pytest.approx(0.832)
    assert j["max_abs_dev"] == pytest.approx(0.001, abs=1e-9)
