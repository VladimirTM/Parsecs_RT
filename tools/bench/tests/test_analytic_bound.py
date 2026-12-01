"""The analytic bound (bench/ANALYTIC_BOUND.md): constants read from the source, the
nominal model against the values measured in date_noi_7 / date_noi_8 (and the
hot-plug captures), and the checks. With the captures:

    BENCH_DATE_NOI_7=.../date_noi_7 BENCH_DATE_NOI_8=.../date_noi_8 pytest tests/test_analytic_bound.py -s
"""
import os
from pathlib import Path

import pytest

import analytic_bound as ab

C = ab.read_constants()


def model(**kw):
    return ab.Model(C, **kw)


def test_constants_from_source():
    v = {k: c.value for k, c in C.items()}
    assert v["ARQ_RTO_ROUNDS"] == 70 and v["ARQ_RTO_MAX_ROUNDS"] == 280 and v["ARQ_MAX_RETRIES"] == 3
    assert v["RAW_RING_BUFFER_SIZE"] == 16 and v["DATA_ENCODING_SIZE"] == 6 and v["SPI_DATA_LENGTH"] == 254
    assert v["PARSECS_WIT_PDU_DATA_SIZE"] == 250 and v["configTICK_RATE_HZ"] == 1000
    assert all(c.line > 0 for c in C.values())
    assert len(ab.find_anchors()) == len(ab.ANCHORS)


def test_frames():
    assert model(workload="W1").req == [24] and model(workload="W1").resp == [26]
    w2 = model(workload="W2")
    assert w2.req == [260] * 4 + [20] and w2.resp == [260] * 4 + [21]


def test_rto_schedule():
    assert model().rto_waits() == [70, 140, 280, 280]


def test_nominal_matches_measurements():
    # date_noi_7: rtt 114 ms; date_noi_8: 4368 ms, the request with one retransmission 4998 ms
    assert model(workload="W1").R(0, worst=False) == 114
    w2 = model(workload="W2")
    assert w2.R(0, worst=False) == 4368
    assert w2.retx_cost(260, 1, worst=False) == 315            # rounds measured on the wire in date_noi_8
    assert w2.R(0, worst=False) + 315 * 2 == 4998
    # hot-plug main (date_noi_11/12): 120 ms with 2 boards, 62 ms with one
    assert model(workload="W1", probes=True).R(0, worst=False) == pytest.approx(120, abs=0.5)
    assert model(workload="W1", probes=True, slaves=1).R(0, worst=False) == pytest.approx(62, abs=0.5)


def test_bound_values():
    w1, w2 = model(workload="W1"), model(workload="W2")
    assert [w1.R(k) for k in range(4)] == [118, 338, 698, 1338]
    assert [w2.R(k) for k in range(4)] == [4388, 5068, 5888, 6988]
    assert [model(workload="W1", fault_model="M2").R(k) for k in range(4)] == [118, 810, 1642, 2754]
    assert w2.link_down(260, worst=False) == 3500
    with pytest.raises(ValueError):
        w1.R(4)


def test_bound_monotone_and_above_nominal():
    for n in (1, 2, 3):
        for p in (False, True):
            for wl in ("W1", "W2"):
                for fm in ("M1", "M2"):
                    m = model(slaves=n, probes=p, workload=wl, fault_model=fm)
                    r = [m.R(k) for k in range(4)]
                    assert r == sorted(r) and r[0] >= m.R(0, worst=False)


def test_check_values():
    m = model(workload="W1")
    assert ab.check_values(m, [202, 114, 114])["ok"]                 # first one carries the L1 start-up
    assert not ab.check_values(m, [114, 119])["ok"]
    assert ab.check_values(m, [114, 300], ks=[0, 1])["ok"]
    assert ab.check_pe7_against_log(m, [114, 300], [0, 1])["ok"]
    assert not ab.check_pe7_against_log(m, [114, 300], [0, 0])["ok"]


def test_log_parser(tmp_path):
    p = tmp_path / "log"
    p.write_text("[Master] comm rx GetResponse TypeID=0x01 value=42 rtt=114ms PASS link=UP retx=0 dropped=0\n"
                 "[Master] mobility rx GetResponse TypeID=0x01 value=43 rtt=114ms PASS link=UP retx=2 dropped=0\n"
                 "[Master] comm rx GetResponse TypeID=0x01 value=42 rtt=300ms PASS link=UP retx=1 dropped=0\n"
                 "[Master] mobility rx GetResponse TypeID=0x01 value=43 rtt=114ms PASS link=UP retx=2 dropped=0\n")
    vals, ks = ab.log_rtts(p)
    assert vals == [114, 114, 300, 114] and ks == [0, 0, 1, 0]


def test_wire_parser():
    import pandas as pd
    body = [0x0C, 5, 0x8C] + [1] * 12
    crc = ab.fcs16(body)
    frame = [0x7E] + body + [crc >> 8, crc & 0xFF]
    r = pd.DataFrame({"t": range(len(frame) + 2), "slave": 8, "mosi": [0] + frame + [0], "miso": 0})
    f = ab.frames(r, "mosi")
    assert len(f) == 1 and f.len[0] == 18 and f.crc_ok[0] and f["first"][0] == 1 and f["last"][0] == 18


D7 = Path(os.environ.get("BENCH_DATE_NOI_7", "/nonexistent"))
D8 = Path(os.environ.get("BENCH_DATE_NOI_8", "/nonexistent"))


@pytest.mark.skipif(not D7.is_dir(), reason="set BENCH_DATE_NOI_7")
def test_date_noi_7():
    m = model(workload="W1")
    vals, ks = ab.log_rtts(D7 / "log")
    r = ab.check_values(m, vals, ks)
    print(f"\nlog: {r}")
    assert r["ok"] and r["n"] == 235
    r = ab.check_pe7_against_log(m, ab.pe7_widths(D7 / "digital.csv"), ks)
    print(f"PE7: {r}")
    assert r["ok"] and r["n"] == 730


@pytest.mark.skipif(not D8.is_dir(), reason="set BENCH_DATE_NOI_8")
def test_date_noi_8():
    m = model(workload="W2")
    vals, ks = ab.log_rtts(D8 / "log")
    r = ab.check_values(m, vals, ks)
    print(f"\nlog: {r}")
    assert r["ok"] and r["n"] == 47 and r["k_max"] == 1
    r = ab.check_pe7_against_log(m, ab.pe7_widths(D8 / "digital.csv"), ks)
    print(f"PE7: {r}")
    assert r["ok"] and r["above_R0"] == 1


@pytest.mark.skipif(not D8.is_dir(), reason="set BENCH_DATE_NOI_8")
def test_date_noi_8_wire():
    w = ab.analyse_wire(D8 / "data.csv")
    for s in ("0x08", "0x09"):
        t = w[s]["turnaround_rounds"]
        assert set(t["slave: DATA in -> ACK out (c)"]) == {1}
        assert set(t["master: ACK in -> next DATA out"]) == {2}
        assert set(t["master: DATA in -> ACK out"]) == {2}
        assert set(t["slave: ACK in -> next DATA out (c)"]) == {1}
    assert [x["gap_rounds"] for x in w["0x08"]["retransmissions"]] == [315]


@pytest.mark.skipif(not D7.is_dir(), reason="set BENCH_DATE_NOI_7")
def test_date_noi_7_wire():
    w = ab.analyse_wire(D7 / "data.csv")
    for s in ("0x08", "0x09"):
        assert w[s]["master_frames"] == {"ACK 6 B": 365, "DATA 24 B": 365}
        assert w[s]["slave_frames"] == {"ACK 6 B": 365, "DATA 26 B": 365}
        t = w[s]["turnaround_rounds"]
        assert t["slave: DATA in -> ACK out (c)"] == {1: 365}
        assert t["master: DATA in -> ACK out"] == {2: 365}
        assert not w[s]["retransmissions"]


def test_w2b_bench_adaptor_frames():
    """W2 of the bench adaptor: 997 B as one BER OctetString (4 B more each way)."""
    w2, w2b = model(workload="W2"), model(workload="W2B")
    assert w2b.req[-1] == w2.req[-1] + 4 and w2b.resp[-1] == w2.resp[-1] + 4
    assert w2b.req[:-1] == w2.req[:-1]
    assert w2b.R(0) > w2.R(0)
