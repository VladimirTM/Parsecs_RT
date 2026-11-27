"""The tools on the validated capture of main (date_noi_7, debug-logs @ eee961c):
730 PE7 pulses on the master, 729 of 114.1 ms and the first one (after boot)
of ~202 ms; master log 235 PASS / 0 FAIL, all rtt=114ms; 120 814 I2C rounds,
0 NACK, SCL held low only by the 364 bus holds.

    BENCH_DATE_NOI_7=".../Capturi Saleale/date_noi_7" pytest tests/test_date_noi_7.py -s
"""
import os
from pathlib import Path

import numpy as np
import pytest

import crossval
import parse_log
import probe_stats
import stats
from saleae_csv import Digital

DATA = Path(os.environ.get("BENCH_DATE_NOI_7", "/nonexistent"))
pytestmark = pytest.mark.skipif(not DATA.is_dir(), reason="set BENCH_DATE_NOI_7 to the date_noi_7 folder")


def find_digital():
    for p in sorted(DATA.rglob("*.csv")):
        head = p.open(errors="replace").readline().lower()
        if head.startswith("time") and ("pin_switch" in head or "channel" in head):
            return p
    pytest.skip("no digital CSV in date_noi_7")


def find_log():
    for p in sorted(DATA.rglob("*")):
        if p.is_file() and p.suffix.lower() not in (".csv", ".sal", ".zip") and "rtt=" in p.read_text(errors="replace"):
            return p
    return None


def find_i2c():
    for p in sorted(DATA.rglob("*.csv")):
        if "start_time" in p.open(errors="replace").readline():
            return p
    return None


@pytest.fixture(scope="module")
def dig():
    return Digital.load(find_digital())


def test_pe7_pulses(dig):
    ch = dig.find("PIN_SWITCH", "PE7")
    s, w = dig.pulses(ch)
    w_ms = w * 1e3
    print(f"\n{len(w)} pulses on {ch}: first {w_ms[0]:.2f} ms, median {np.median(w_ms):.3f} ms, "
          f"min {w_ms[1:].min():.3f}, max {w_ms[1:].max():.3f}")
    assert len(w) == 730
    assert w_ms[0] == pytest.approx(202, abs=2)
    rest = w_ms[1:]
    assert len(rest) == 729
    assert np.all(np.abs(rest - 114.1) < 0.1)
    d = stats.describe(rest)
    print({k: round(v, 5) if isinstance(v, float) else v for k, v in d.items()})
    assert d["CoV"] < 1e-3


def test_cycle_period(dig):
    ch = dig.find("PIN_SWITCH", "PE7")
    s, _ = dig.pulses(ch)
    starts = s[::2]          # comm then mobility in every cycle
    j = stats.activation_jitter(starts[1:])
    print(f"\ncycle: {j}")
    # the cycle starts at a 1 ms task tick, so the PE7-to-PE7 period moves by tens of us
    assert j["nominal"] == pytest.approx(0.83195, abs=1e-4)
    assert j["max_abs_dev"] < 50e-6


def test_probe_stats(dig):
    ch = dig.find("PIN_SWITCH", "PE7")
    st = probe_stats.channel_stats(dig, ch)
    print(f"\n{st}")
    assert st["N"] == 730 and st["WCET_us"] == pytest.approx(202000, rel=0.02)


def test_wire_stats():
    import wire_stats
    from saleae_csv import load_i2c_table
    p = find_i2c()
    if p is None:
        pytest.skip("no I2C analyser export in date_noi_7")
    out = wire_stats.bus_stats(load_i2c_table(p))
    d = out["duration_us"]
    print(f"\n{out['transactions']} rounds, NACK {out['nack_addr']}, duration {d['min']:.1f}-{d['max']:.1f} us, "
          f"excess {out['excess']}, occupancy {out['occupancy']:.4f}")
    assert out["transactions"] == 120814 and out["nack_addr"] == 0
    assert 104 <= d["min"] and d["max"] <= 111
    assert out["excess"]["max_us"] < 5


def test_scl_low(dig):
    import wire_stats
    out = wire_stats.scl_low(dig)
    print(f"\n{out}")
    assert out["holds"] == 364 and out["above_threshold"] == 0


def test_legacy_crossval_with_log(dig):
    log = find_log()
    if log is None:
        pytest.skip("no master log with rtt= in date_noi_7")
    out = crossval.legacy(dig, log, dig.find("PIN_SWITCH", "PE7"))
    print(f"\n{out}")
    assert out["ok"]
    df = parse_log.parse_legacy_rtt(log)
    assert (~df["fail"]).all()
