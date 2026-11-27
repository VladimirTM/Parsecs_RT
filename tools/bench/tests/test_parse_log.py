from pathlib import Path

import pytest

import parse_log
from synth import LineWriter, boot, master_run

C_LOGS = Path(__file__).resolve().parents[3] / "test" / "bench" / "out"


def test_roundtrip_synthetic():
    w = LineWriter(start=5)
    boot(w, "master")
    samples = master_run(w, n_per_slave=20, warm=3)
    log = parse_log.parse_text("noise line\n" + w.text())
    assert len(log.boots) == 1 and log.boots[0]["cc"] == "12.3.1 20231009"
    assert log.boots[0]["flags"] == "-O2 -DBENCH"
    r = log.last_run
    assert r.params == {"w": "1", "slaves": "3"} and r.target == {"n": "100"}
    df = r.samples_df()
    assert len(df) == 40 and len(r.samples) == len(samples) == 46
    assert df["rtt_us"].median() == pytest.approx(114100, abs=50)
    assert r.end["reason"] == "target"
    assert not log.gaps and log.other == ["noise line"]


def test_gaps_and_reboots():
    text = "@0 BOOT role=slave stack=x\n@1 STAT inj=0\n@3 STAT inj=1\n@0 BOOT role=slave stack=x\n@1 STAT inj=0\n"
    log = parse_log.parse_text(text)
    assert log.gaps == [(0, 2, 3)]
    assert len(log.boots) == 2
    # a reboot whose @0 BOOT was lost: the counter going back starts a new segment
    log = parse_log.parse_text("@7 STAT inj=0\n@8 STAT inj=0\n@2 STAT inj=0\n@3 STAT inj=0\n")
    assert log.gaps == []


def test_run_interrupted_by_reset():
    text = ("@0 BOOT role=slave\n@1 RUN_START exp=E5 params=id=43 target=- min_s=0 max_s=10 id_ok=1 t=1\n"
            "@2 STAT inj=0\n@0 BOOT role=slave\n@1 STATUS state=idle\n")
    log = parse_log.parse_text(text)
    assert len(log.runs) == 1 and log.runs[0].end is None and len(log.boots) == 2


def test_legacy_rtt(tmp_path):
    p = tmp_path / "log.txt"
    p.write_text("GetRequest comm PASS rtt=202ms link=UP retx=0 dropped=0\nheartbeat 3\nGetRequest mobility PASS rtt=114ms\n")
    df = parse_log.parse_legacy_rtt(p)
    assert list(df["rtt_ms"]) == [202, 114] and df["pass"].all()


@pytest.mark.skipif(not (C_LOGS / "app_master_w1.log").exists(), reason="run make -C test/bench run first")
def test_parses_firmware_output():
    """The log written by the C application in the host test parses back."""
    log = parse_log.parse_file(C_LOGS / "app_master_w1.log")
    r = log.last_run
    assert log.boots[0]["role"] == "master"
    assert r.end["reason"] == "target" and r.end["n"] == "200"
    df = r.samples_df()
    assert len(df) == 400
    assert (df["status"] == 0).all()
    assert df["rtt_us"].unique().tolist() == [57000.0]
    assert not log.gaps
    seqs = [s[0] for s in r.samples]
    assert all(b - a == 1 for a, b in zip(seqs, seqs[1:]))


@pytest.mark.skipif(not (C_LOGS / "app_master_w2.log").exists(), reason="run make -C test/bench run first")
def test_parses_firmware_w2_with_corruption():
    r = parse_log.parse_file(C_LOGS / "app_master_w2.log").last_run
    df = r.samples_df()
    assert (df["work"] == 2).all()
    assert (df["status"] == 2).sum() == 8
