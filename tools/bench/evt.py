#!/usr/bin/env python3
"""Optional pWCET by extreme value theory (plan 6.5, MBPTA).

Block maxima -> Gumbel and GEV fits -> pWCET at a per-request exceedance
probability (1e-9 by default). The estimate is reported only if the
independence (Ljung-Box on the maxima, runs test) and identical-distribution
(two-sample KS between the halves) tests pass; otherwise valid=False with the
reason, which is itself the result to report.
"""
from __future__ import annotations

import argparse
import json
import math
import sys

import numpy as np
from scipy import stats as st


def block_maxima(x, size=50):
    x = np.asarray(x, dtype=float)
    nb = len(x) // size
    return x[: nb * size].reshape(nb, size).max(axis=1)


def ljung_box(x, lags=10):
    x = np.asarray(x, dtype=float) - np.mean(x)
    n = len(x)
    den = np.dot(x, x)
    q = 0.0
    lags = min(lags, n - 2)
    for k in range(1, lags + 1):
        r = np.dot(x[:-k], x[k:]) / den
        q += r * r / (n - k)
    q *= n * (n + 2)
    return float(q), float(st.chi2.sf(q, lags))


def runs_test(x):
    """Wald-Wolfowitz runs test about the median; returns (z, p)."""
    x = np.asarray(x, dtype=float)
    med = np.median(x)
    s = x[x != med] > med
    n1, n2 = int(s.sum()), int((~s).sum())
    if n1 == 0 or n2 == 0:
        return math.nan, 0.0
    runs = 1 + int((s[1:] != s[:-1]).sum())
    mu = 2 * n1 * n2 / (n1 + n2) + 1
    var = 2 * n1 * n2 * (2 * n1 * n2 - n1 - n2) / ((n1 + n2) ** 2 * (n1 + n2 - 1))
    z = (runs - mu) / math.sqrt(var)
    return float(z), float(2 * st.norm.sf(abs(z)))


def pwcet(x, block=50, p_request=1e-9, alpha=0.05) -> dict:
    m = block_maxima(x, block)
    out = {"block": block, "n_blocks": int(len(m)), "p_request": p_request}
    if len(m) < 20:
        out.update(valid=False, reason=f"only {len(m)} block maxima (need >= 20)")
        return out
    q_lb, p_lb = ljung_box(m)
    z_runs, p_runs = runs_test(m)
    half = len(m) // 2
    ks = st.ks_2samp(m[:half], m[half:])
    out["tests"] = {"ljung_box_p": p_lb, "runs_p": p_runs, "ks_halves_p": float(ks.pvalue)}
    # per-block exceedance probability for a per-request probability p
    p_block = 1.0 - (1.0 - p_request) ** block if p_request > 1e-12 else block * p_request
    gum = st.gumbel_r.fit(m)
    gev = st.genextreme.fit(m)
    out["gumbel"] = {"loc": gum[0], "scale": gum[1], "pwcet": float(st.gumbel_r.isf(p_block, *gum))}
    out["gev"] = {"shape": gev[0], "loc": gev[1], "scale": gev[2], "pwcet": float(st.genextreme.isf(p_block, *gev))}
    out["max_observed"] = float(np.max(x))
    failed = [k for k, v in out["tests"].items() if v < alpha]
    out["valid"] = not failed
    out["reason"] = "ok" if not failed else "failed: " + ", ".join(failed)
    return out


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("samples_csv", help="CSV with an rtt_us column (parse_log.py --samples)")
    ap.add_argument("--block", type=int, default=50)
    ap.add_argument("--p", type=float, default=1e-9)
    a = ap.parse_args(argv)
    import pandas as pd
    x = pd.read_csv(a.samples_csv)
    x = x[x["status"] == 0]["rtt_us"].to_numpy()
    print(json.dumps(pwcet(x, a.block, a.p), indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
