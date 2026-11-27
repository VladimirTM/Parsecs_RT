import numpy as np
import pytest
from scipy import stats as st

import evt


def test_gumbel_fit_recovers_parameters():
    rng = np.random.default_rng(10)
    x = rng.normal(100.0, 2.0, 100_000)
    r = evt.pwcet(x, block=50, p_request=1e-9)
    assert r["n_blocks"] == 2000
    assert r["valid"], r["reason"]
    # maxima of 50 normals: location ~ mean + 2.05 sd
    assert r["gumbel"]["loc"] == pytest.approx(100 + 2 * 2.05, abs=0.3)
    assert r["gumbel"]["pwcet"] > r["max_observed"]


def test_known_gumbel_maxima():
    rng = np.random.default_rng(11)
    m = st.gumbel_r.rvs(loc=10, scale=2, size=4000, random_state=rng)
    loc, scale = st.gumbel_r.fit(m)
    assert loc == pytest.approx(10, abs=0.15) and scale == pytest.approx(2, abs=0.1)


def test_dependent_series_is_rejected():
    rng = np.random.default_rng(12)
    t = np.arange(50_000)
    x = 100 + 5 * np.sin(2 * np.pi * t / 5000) + rng.normal(0, 0.5, len(t))
    r = evt.pwcet(x, block=50)
    assert not r["valid"]
    assert "failed" in r["reason"]


def test_too_few_blocks():
    assert not evt.pwcet(np.ones(100), block=50)["valid"]
