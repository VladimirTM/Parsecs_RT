import numpy as np
import pandas as pd
import pytest

import crossval
import parse_log
import probe_stats
import wire_stats
from saleae_csv import Digital, load_i2c_table
from synth import LineWriter, boot, digital_csv, master_run


def make(tmp_path, noise_us=0.0, n=30, extra_pulse=False):
    w = LineWriter()
    boot(w, "master")
    samples = master_run(w, n_per_slave=n, warm=2)
    run = parse_log.parse_text(w.text()).last_run
    p = tmp_path / "digital.csv"
    digital_csv(p, samples, noise_us=noise_us, extra_pulse=extra_pulse)
    return Digital.load(p), run, samples


def test_crossval_ok_and_limits(tmp_path):
    dig, run, samples = make(tmp_path, noise_us=0.05)
    out = crossval.crossval(dig, run)
    assert out["ok"], out
    assert out["pairs"] == len(samples) and out["max_diff_us"] < 0.5
    dig, run, _ = make(tmp_path, noise_us=2.0)
    out = crossval.crossval(dig, run)
    assert not out["ok"] and out["reason"] == "diff above limit"


def test_crossval_count_mismatch(tmp_path):
    dig, run, samples = make(tmp_path)
    run.samples = run.samples[1:]        # one sample missing in the log
    out = crossval.crossval(dig, run)
    assert not out["ok"] and out["offset"] == -1


def test_pulses_and_probe_stats(tmp_path):
    dig, run, samples = make(tmp_path, n=50)
    s, wdt = dig.pulses("PE7")
    assert len(s) == len(samples)
    assert np.median(wdt) == pytest.approx(0.1141, abs=1e-4)
    t0, t1 = probe_stats.run_window(dig, "PE14")
    st = probe_stats.channel_stats(dig, "PE8", t0, t1)
    assert st["N"] == len(samples)
    assert st["WCET_us"] == pytest.approx(20.0, abs=1e-3) and st["AET_us"] == pytest.approx(20.0, abs=1e-3)
    assert 0 < st["U"] < 0.001
    pe7 = probe_stats.channel_stats(dig, "PE7", t0, t1)
    assert pe7["U"] > 0.85           # PE7 high most of the time (2 x 114 ms per ~238 ms cycle)


def test_wire_stats(tmp_path):
    rows = []
    t = 0.0
    for k in range(100):
        # S addr(W) data Sr addr(R) data P : one PARSECS-like round of ~105 us
        rows += [("I2C", "start", t, 0), ("I2C", "address", t + 2e-6, 22e-6), ("I2C", "data", t + 25e-6, 22e-6),
                 ("I2C", "start", t + 53e-6, 0), ("I2C", "address", t + 55e-6, 22e-6),
                 ("I2C", "data", t + 80e-6, 22e-6), ("I2C", "stop", t + 104e-6, 1e-6)]
        t += 1e-3
    df = pd.DataFrame(rows, columns=["name", "type", "start_time", "duration"])
    df["ack"] = True
    p = tmp_path / "i2c.csv"
    df.to_csv(p, index=False)
    out = wire_stats.bus_stats(load_i2c_table(p), useful_bytes=50)
    assert out["transactions"] == 100 and out["wire_bytes"] == 400
    assert out["duration_us"]["P50"] == pytest.approx(105.0, abs=0.01)
    assert out["gap_us"]["P50"] == pytest.approx(895.0, abs=0.01)
    assert out["occupancy"] == pytest.approx(105 / 1000, rel=0.02)
    assert out["efficiency"] == pytest.approx(0.125)
    assert out["excess"]["over_1us"] == 0


def test_scl_low(tmp_path):
    p = tmp_path / "d.csv"
    # SCL: normal 1.25 us lows, two of 3.5/4 us, one 500 ms hold
    t, rows, v = 0.0, [], 1
    rows.append((0.0, 1))
    lows = [1.25e-6] * 50 + [3.5e-6, 4e-6] + [1.25e-6] * 10 + [0.5]
    for lw in lows:
        t += 1.25e-6
        rows.append((t, 0))
        t += lw
        rows.append((t, 1))
    pd.DataFrame(rows, columns=["Time [s]", "SCL"]).to_csv(p, index=False)
    out = wire_stats.scl_low(Digital.load(p), above_us=3.0)
    assert out["above_threshold"] == 2 and out["holds"] == 1
    assert out["low_max_us"] == pytest.approx(4.0, abs=1e-3)
    assert out["low_P50_us"] == pytest.approx(1.25, abs=1e-3)
