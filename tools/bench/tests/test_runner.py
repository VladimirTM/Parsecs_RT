"""runner.py end to end with simulated boards (in-memory serial ports), a
stubbed Logic 2 API and a fake OpenOCD."""
import json

import pytest

import runner
from sim_board import FakeSerial, SimBoard
from synth import digital_csv


class StubSaleae:
    calls = []

    def __init__(self, cfg, master):
        self.cfg, self.master = cfg, master

    def start(self):
        StubSaleae.calls.append("start")

    def stop_and_export(self, out_dir):
        StubSaleae.calls.append("export")
        out_dir.mkdir(parents=True, exist_ok=True)
        digital_csv(out_dir / "digital.csv", self.master.samples)
        return {"sample_rate": 25_000_000, "channels": {2: "PE7", 8: "PE14"}}

    def close(self):
        pass


@pytest.fixture
def bench(tmp_path):
    sims = {"master": SimBoard("master", fail_exp={"E3": 1, "BAD": 99}),
            "comm": SimBoard("slave", 0), "mobility": SimBoard("slave", 1)}
    for s in sims.values():
        s.start()
    fw = {}
    for cfg in ("C0", "C1"):
        fw[cfg] = {}
        for b in sims:
            p = tmp_path / f"{b}_{cfg}.elf"
            p.write_bytes(f"{b}{cfg}".encode())
            fw[cfg][b] = str(p)
    station = {
        "boards": {b: {"port": s.path, "stlink": f"SN_{b}"} for b, s in sims.items()},
        "openocd": {"program": ["openocd", "-c", "adapter serial {serial}", "-c", "program {elf} verify reset exit"],
                    "reset": ["openocd", "-c", "adapter serial {serial}", "-c", "init; reset run; shutdown"]},
        "saleae": {"channels": {2: "PE7", 8: "PE14"}},
        "timing": {"after_reset_s": 0.1, "boot_wait_s": 0.5, "end_margin_s": 5, "log_settle_s": 0.2},
    }
    calls = []
    by_path = {s.path: s for s in sims.values()}

    def opener(port, timeout=0.2):
        return FakeSerial(by_path[port], timeout)

    yield sims, fw, station, calls, tmp_path, opener
    for s in sims.values():
        s.close()


def session(name, cfg, fw, runs):
    return {"stack": "sim", "name": name, "config": cfg, "firmware": fw[cfg], "slaves": [0, 1],
            "git": "abc1234", "est_cycle_ms": {}, "runs": runs}


def test_campaign_with_retries(bench):
    sims, fw, station, calls, tmp, opener = bench
    plan = {"campaign": "pilot", "seed": 1, "sessions": [
        session("E1_C0_s1", "C0", fw, [{"exp": "E1", "params": {"w": 1, "slaves": 3, "warm": 0},
                                        "target": {"n": 20}, "min_s": 0, "max_s": 60}]),
        session("C1_rest", "C1", fw, [
            {"exp": "E3", "params": {"w": 1, "fm": "bern", "p": "1e-3", "fdir": "both", "fseed": 5, "warm": 0},
             "target": {"n": 10, "ev": 0}, "min_s": 0, "max_s": 60},
            {"exp": "BAD", "params": {"w": 1, "warm": 0}, "target": {"n": 5}, "min_s": 0, "max_s": 60}]),
    ]}
    msgs = []
    r = runner.Runner(plan, station, tmp / "out", serial_opener=opener,
                      saleae_factory=lambda cfg: StubSaleae(cfg, sims["master"]), cmd=cmd_of(calls, sims),
                      log=msgs.append)
    rep = r.run()
    assert rep["valid"] == 2 and rep["failed"] == 1, msgs
    res = {x["exp"]: x for x in rep["results"]}
    assert res["E1"]["attempts"] == 1 and res["E3"]["attempts"] == 2 and not res["BAD"]["ok"]
    base = tmp / "out" / "pilot"
    e1 = base / "sim" / "E1_C0_s1"
    for f in ("master.log", "comm.log", "mobility.log", "meta.json", "validation.json", "capture/digital.csv"):
        assert (e1 / f).exists(), f
    meta = json.loads((e1 / "meta.json").read_text())
    assert meta["reset_between_sessions"].startswith("ST-LINK")
    assert meta["params_str"] == "w=1,slaves=3,warm=0" and meta["target_str"] == "n=20"
    assert meta["slave_params_str"]["mobility"] == "warm=0,id=43"
    e3 = json.loads((base / "sim" / "E3_C1_s2" / "meta.json").read_text())
    assert e3["slave_params_str"]["comm"] == "fm=bern,p=1e-3,fdir=both,fseed=6,warm=0,id=42"
    assert e3["attempt"] == 2
    assert (base / "failed" / "sim" / "E3_C1_s2_a1").exists()
    assert len(list((base / "failed" / "sim").glob("BAD_C1_s2_a*"))) == 3
    # flashed every board for C0 and again for C1; reset each board once per session
    progs = [c for c in calls if any(a.startswith("program ") for a in c)]
    resets = [c for c in calls if "init; reset run; shutdown" in c]
    assert len(progs) == 6 and len(resets) == 6
    # the commands each board received
    assert "RUN E1 w=1,slaves=3,warm=0 n=20 0 60" in sims["master"].commands
    assert any(c.startswith("RUN E1 warm=0,id=42 - 0 60") for c in sims["comm"].commands)
    assert sims["comm"].commands.count("STOP") == 6     # one per run attempt: E1 + 2 x E3 + 3 x BAD
    assert StubSaleae.calls.count("start") == StubSaleae.calls.count("export") == 6

    # second campaign run: nothing to flash
    calls.clear()
    plan["sessions"] = plan["sessions"][1:]
    plan["sessions"][0]["runs"] = plan["sessions"][0]["runs"][:1]
    sims["master"].fail_exp = {}
    rep = runner.Runner(plan, station, tmp / "out", serial_opener=opener,
                        saleae_factory=lambda cfg: StubSaleae(cfg, sims["master"]), cmd=cmd_of(calls, sims),
                        log=msgs.append).run()
    assert rep["valid"] == 1
    assert not [c for c in calls if any(a.startswith("program ") for a in c)]


def cmd_of(calls, sims):
    def cmd(argv):
        calls.append(argv)
        prog = next((a for a in argv if a.startswith("program ")), None)
        if prog:
            elf = prog.split()[1]
            board = next(b for b in sims if f"SN_{b}" in " ".join(argv))
            sims[board].cfg = elf.rsplit("_", 1)[1].split(".")[0]
    return cmd


def test_manual_flash_and_command_reset(bench):
    """No hub: the runner asks for a manual flash, resets through the USB RESET
    command and re-asks for a board that still has the wrong firmware."""
    sims, fw, station, calls, tmp, opener = bench
    station = dict(station, flash="manual", reset="command")
    station.pop("openocd")
    asked = []

    def prompt(msg):
        asked.append(msg)
        if len(asked) == 1:
            for b in ("master", "comm"):        # mobility forgotten the first time
                sims[b].cfg = "C1"
        else:
            sims["mobility"].cfg = "C1"
        return ""

    msgs = []
    plan = {"campaign": "pilot", "seed": 1, "sessions": [
        session("E1_C1_s1", "C1", fw, [{"exp": "E1", "params": {"w": 1, "warm": 0}, "target": {"n": 10},
                                        "min_s": 0, "max_s": 60}])]}
    r = runner.Runner(plan, station, tmp / "man", serial_opener=opener,
                      saleae_factory=lambda cfg: StubSaleae(cfg, sims["master"]), cmd=cmd_of(calls, sims),
                      log=msgs.append, prompt=prompt)
    rep = r.run()
    assert rep["valid"] == 1, msgs
    assert len(asked) == 2
    assert any("mobility: cfg=C0" in m for m in msgs)
    assert not calls                                  # no OpenOCD at all
    assert all(s.resets == 2 for s in sims.values())  # one RESET per check
    meta = json.loads((tmp / "man" / "pilot" / "sim" / "E1_C1_s1" / "meta.json").read_text())
    assert meta["reset_between_sessions"].startswith("software reset")
    assert meta["flashed"] == {"master": "manual", "comm": "manual", "mobility": "manual"}
    # same firmware again: no prompt
    asked.clear()
    rep = runner.Runner(plan, station, tmp / "man", serial_opener=opener,
                        saleae_factory=lambda cfg: StubSaleae(cfg, sims["master"]), cmd=cmd_of(calls, sims),
                        log=msgs.append, prompt=prompt).run()
    assert rep["valid"] == 1 and not asked


def test_setup_prompt_only_when_it_changes(bench):
    sims, fw, station, calls, tmp, opener = bench
    asked = []
    run = [{"exp": "E1", "params": {"w": 1, "warm": 0}, "target": {"n": 5}, "min_s": 0, "max_s": 60}]
    plan = {"campaign": "pilot", "seed": 1, "sessions": [
        dict(session("a", "C0", fw, run), setup="comm + mobility"),
        dict(session("b", "C0", fw, run), setup="comm + mobility"),
        dict(session("c", "C0", fw, run), setup="comm only")]}
    rep = runner.Runner(plan, station, tmp / "setup", serial_opener=opener,
                        saleae_factory=lambda cfg: StubSaleae(cfg, sims["master"]), cmd=cmd_of(calls, sims),
                        log=lambda m: None, prompt=lambda m: asked.append(m) or "").run()
    assert rep["valid"] == 3
    assert len(asked) == 2 and "comm only" in asked[1]
    meta = json.loads((tmp / "setup" / "pilot" / "sim" / "E1_C0_s3" / "meta.json").read_text())
    assert meta["setup"] == "comm only"


def test_rename_channels(tmp_path):
    p = tmp_path / "digital.csv"
    p.write_text("Time [s],Channel 2,Channel 8\n0.0,0,0\n1.0,1,0\n")
    runner.rename_channels(p, {2: "PE7", 8: "PE14"})
    assert p.read_text().splitlines()[0] == "Time [s],PE7,PE14"


def test_slave_params():
    p = {"w": 2, "fm": "per", "n": 97, "fdir": "s", "fseed": 10, "hold": 100}
    assert runner.slave_params(p, "pm") == {"fm": "per", "n": 97, "fdir": "s", "fseed": 13, "id": 44}
