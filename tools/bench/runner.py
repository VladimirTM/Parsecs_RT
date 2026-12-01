#!/usr/bin/env python3
"""Automatic runner of a bench campaign (plan 5, phase 8).

    runner.py plan.yaml --station station.yaml --out "Capturi Saleale/bench" [--dry-run]

plan.yaml comes from run_order.py; station.yaml describes the bench PC
(serial ports, flash and reset method, Saleae channels; example in
station.example.yaml). For every session: get the boards whose firmware
changed flashed (flash: manual -> the runner stops, lists which .elf goes on
which board and waits for Enter; flash: openocd -> through ST-LINK), reset
them (reset: command -> USB "RESET" command, NVIC_SystemReset; reset: stlink
-> OpenOCD; reset: uhubctl -> power cycle), recorded in meta.json, and check
the BOOT headers (stack, configuration, git, board index) against the
session (manual flash: a wrong board is reported and flashed again); then
for every run: RUN on the slaves, start the
Saleae capture (Logic 2 automation API), RUN on the master, wait for RUN_END
(forwarding the slaves' injection counts with EVREMOTE when the target counts
events), STOP the slaves, stop and export the capture, write the logs and
meta.json, run validate_run.py, and repeat an invalid run (at most 2 times).
Runs that stay invalid go to <out>/<campaign>/failed/.

Layout: <out>/<campaign>/<stack>/<exp>_<config>_s<session>/
          master.log comm.log mobility.log [pm.log] meta.json validation.json
          capture/digital.csv capture/i2c.csv capture/capture.sal
"""
from __future__ import annotations

import argparse
import datetime as dt
import hashlib
import json
import os
import queue
import re
import shutil
import subprocess
import sys
import threading
import time
from pathlib import Path

import yaml

import validate_run

LINE_RE = re.compile(r"@(\d+) ([A-Z_]+)(?: (.*))?$")
SLAVE_BOARDS = ("comm", "mobility", "pm")
SLAVE_PARAM_KEYS = ("fm", "p", "n", "fdir", "fseed", "warm")
IDENTITY = {"comm": 42, "mobility": 43, "pm": 44}
MAX_RETRIES = 2


def fmt_list(d: dict | None) -> str:
    if not d:
        return "-"
    return ",".join(f"{k}={v}" for k, v in d.items())


def slave_params(params: dict, board: str) -> dict:
    out = {k: params[k] for k in SLAVE_PARAM_KEYS if k in params}
    if "fseed" in out:
        out["fseed"] = int(out["fseed"]) + 1 + SLAVE_BOARDS.index(board)   # independent stream per board
    out["id"] = IDENTITY[board]
    return out


def estimate_run_s(run: dict, est_cycle_ms: dict) -> float:
    p = run.get("params", {}) or {}
    t = run.get("target", {}) or {}
    w = f"W{p.get('w', 1)}"
    cyc = est_cycle_ms.get(w, 250 if w == "W1" else 9000) / 1000.0
    need = t.get("n", 0) * cyc
    ev = t.get("ev", 0)
    if ev:
        if "nrst_mean" in p:
            need = max(need, ev * (p["nrst_mean"] + p.get("nrst", 0)) / 1000.0)
        elif "hold_every" in p:
            need = max(need, ev * (p["hold_every"] * cyc + p.get("hold", 0) / 1000.0))
    dur = min(max(run["min_s"], need), run["max_s"])
    return p.get("warm", 30) + dur + 60.0     # + exports, validation


def estimate(plan: dict, flash_s: float = 40.0) -> list[dict]:
    """flash_s: time per firmware change (OpenOCD ~40 s, manual ~180 s for 3 boards)."""
    rows = []
    last_fw = {}
    for s in plan["sessions"]:
        fw = s["firmware"]
        flash = any(last_fw.get(b) != f for b, f in fw.items())
        last_fw.update(fw)
        sess_s = (flash_s if flash else 0.0) + 15.0
        for r in s["runs"]:
            rs = estimate_run_s(r, s.get("est_cycle_ms", {}))
            rows.append({"stack": s["stack"], "session": s["name"], "config": s["config"], "exp": r["exp"],
                         "params": fmt_list(r.get("params")), "target": fmt_list(r.get("target")),
                         "est_s": rs + sess_s, "flash": flash})
            sess_s = 0.0
            flash = False
    return rows


# -------------------------------------------------------------- serial ----
class Board:
    """One USB CDC port with a reader thread. Survives the port disappearing
    (USB re-enumeration after a reset of that board) by reopening it."""

    def __init__(self, name, port, opener, session_log: Path):
        self.name, self.port, self.opener = name, port, opener
        self.ser = None
        self.lines = queue.Queue()
        self.stop_evt = threading.Event()
        self.lock = threading.Lock()
        self.sink = open(session_log, "ab")
        self.thread = threading.Thread(target=self._loop, daemon=True)
        self.reconnects = 0

    def start(self):
        self.thread.start()

    def set_sink(self, path: Path):
        with self.lock:
            self.sink.close()
            self.sink = open(path, "ab")

    def _open(self):
        while not self.stop_evt.is_set():
            try:
                self.ser = self.opener(self.port, timeout=0.2)
                return True
            except Exception:
                time.sleep(0.2)
        return False

    def _loop(self):
        buf = b""
        first = True
        while not self.stop_evt.is_set():
            if self.ser is None:
                if not self._open():
                    return
                if not first:
                    self.reconnects += 1
                first = False
            try:
                chunk = self.ser.read(4096)
            except Exception:
                try:
                    self.ser.close()
                except Exception:
                    pass
                self.ser = None
                time.sleep(0.2)
                continue
            if not chunk:
                continue
            with self.lock:
                self.sink.write(chunk)
                self.sink.flush()
            buf += chunk
            while b"\n" in buf:
                line, buf = buf.split(b"\n", 1)
                text = line.decode(errors="replace").rstrip("\r")
                i = text.find("@")
                m = LINE_RE.match(text[i:]) if i >= 0 else None
                if m:
                    self.lines.put((m.group(2), m.group(3) or "", time.monotonic()))

    def send(self, cmd: str):
        for _ in range(100):    # up to 10 s: the CDC port comes back ~1-2 s after a reset
            try:
                if self.ser is not None:
                    self.ser.write((cmd + "\n").encode())
                    return
            except Exception:
                pass
            time.sleep(0.1)
        raise RuntimeError(f"{self.name}: cannot write to {self.port}")

    def drain(self):
        while True:
            try:
                self.lines.get_nowait()
            except queue.Empty:
                return

    def wait_for(self, typ: str, timeout: float, on_line=None):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            try:
                t, rest, _ = self.lines.get(timeout=min(0.2, max(0.01, end - time.monotonic())))
            except queue.Empty:
                continue
            if on_line:
                on_line(t, rest)
            if t == typ:
                return rest
        return None

    def close(self):
        self.stop_evt.set()
        self.thread.join(timeout=2)
        try:
            if self.ser:
                self.ser.close()
        except Exception:
            pass
        self.sink.close()


def kv(rest: str) -> dict:
    return {k: v for k, v in (p.split("=", 1) for p in rest.split() if "=" in p)}


# -------------------------------------------------------------- saleae ----
class Saleae:
    """Logic 2 automation (pip install logic2-automation; Logic 2 running
    with the automation server enabled, port 10430)."""

    def __init__(self, cfg: dict):
        from saleae import automation  # noqa: import only when used
        self.a = automation
        self.cfg = cfg
        self.mgr = automation.Manager.connect(port=cfg.get("port", 10430))
        self.cap = None

    def start(self):
        a = self.a
        chans = sorted(int(k) for k in self.cfg["channels"])
        dev = a.LogicDeviceConfiguration(enabled_digital_channels=chans,
                                         digital_sample_rate=int(self.cfg.get("sample_rate", 25_000_000)),
                                         digital_threshold_volts=float(self.cfg.get("threshold_v", 3.3)))
        cc = a.CaptureConfiguration(capture_mode=a.ManualCaptureMode())
        self.cap = self.mgr.start_capture(device_id=self.cfg.get("device_id"), device_configuration=dev,
                                          capture_configuration=cc)

    def stop_and_export(self, out_dir: Path) -> dict:
        out_dir.mkdir(parents=True, exist_ok=True)
        names = {int(k): v for k, v in self.cfg["channels"].items()}
        inv = {v: k for k, v in names.items()}
        self.cap.stop()
        info = {"sample_rate": self.cfg.get("sample_rate", 25_000_000), "channels": names}
        if self.cfg.get("save_sal", True):
            self.cap.save_capture(filepath=str(out_dir / "capture.sal"))
        if self.cfg.get("export_i2c", True) and "SCL" in inv and "SDA" in inv:
            i2c = self.cap.add_analyzer("I2C", label="I2C", settings={"SCL": inv["SCL"], "SDA": inv["SDA"]})
            self.cap.export_data_table(filepath=str(out_dir / "i2c.csv"), analyzers=[i2c])
        probe = [k for k, v in names.items() if v not in ("SCL", "SDA")]
        self.cap.export_raw_data_csv(directory=str(out_dir), digital_channels=probe)
        rename_channels(out_dir / "digital.csv", names)
        self.cap.close()
        self.cap = None
        return info

    def close(self):
        try:
            self.mgr.close()
        except Exception:
            pass


def rename_channels(csv: Path, names: dict):
    """Logic 2 exports 'Channel N'; the tools expect the pin names."""
    if not csv.exists():
        return
    with open(csv, "r+") as f:
        head = f.readline()
        rest = f.read()
        cols = [c.strip() for c in head.split(",")]
        for i, c in enumerate(cols):
            m = re.fullmatch(r"Channel (\d+)", c)
            if m and int(m.group(1)) in names:
                cols[i] = names[int(m.group(1))]
        f.seek(0)
        f.write(",".join(cols) + "\n" + rest)
        f.truncate()


# ------------------------------------------------------------- runner ----
def sha256(path) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for b in iter(lambda: f.read(1 << 20), b""):
            h.update(b)
    return h.hexdigest()


class Runner:
    def __init__(self, plan, station, out_root, serial_opener=None, saleae_factory=None, cmd=None,
                 force_flash=False, log=print, prompt=input):
        self.plan, self.station, self.root = plan, station, Path(out_root)
        self.base = self.root / plan["campaign"]
        self.base.mkdir(parents=True, exist_ok=True)
        if serial_opener is None:
            import serial
            serial_opener = serial.serial_for_url
        self.opener = serial_opener
        self.saleae_factory = saleae_factory
        self.cmd = cmd or (lambda argv: subprocess.run(argv, check=True, capture_output=True, text=True))
        self.force_flash = force_flash
        self.log = log
        self.state_path = self.base / "flash_state.json"
        self.state = json.loads(self.state_path.read_text()) if self.state_path.exists() else {}
        self.timing = station.get("timing", {})
        self.results = []
        self.prompt = prompt
        has_ocd = bool(station.get("openocd", {}).get("program"))
        self.flash_mode = station.get("flash", "openocd" if has_ocd else "manual")
        self.reset_mode = station.get("reset", "uhubctl" if station.get("uhubctl") else ("stlink" if has_ocd else "command"))

    # --- hardware -------------------------------------------------------
    def _fmt(self, template: list[str], **kw) -> list[str]:
        return [t.format(**kw) for t in template]

    def needs_flash(self, board: str, elf: str) -> bool:
        key = f"{board}:{self.station['boards'][board].get('stlink', '')}"
        return self.force_flash or self.state.get(key) != sha256(elf)

    def mark_flashed(self, board: str, elf: str):
        key = f"{board}:{self.station['boards'][board].get('stlink', '')}"
        self.state[key] = sha256(elf)
        self.state_path.write_text(json.dumps(self.state, indent=2))

    def flash(self, board: str, elf: str):
        key = f"{board}:{self.station['boards'][board].get('stlink', '')}"
        digest = sha256(elf)
        if not self.force_flash and self.state.get(key) == digest:
            return False
        sn = self.station["boards"][board].get("stlink", "")
        self.log(f"  flash {board} <- {elf}")
        self.cmd(self._fmt(self.station["openocd"]["program"], serial=sn, elf=elf))
        self.state[key] = digest
        self.state_path.write_text(json.dumps(self.state, indent=2))
        return True

    def reset(self, boards: list[str], ports: dict | None = None) -> str:
        if self.reset_mode == "command":
            for b in [b for b in boards if b != "master"] + ["master"]:
                x = ports[b]
                x.drain()
                x.send("RESET")
                if x.wait_for("OK", self.timing.get("reset_ack_s", 2.0)) is None:
                    self.log(f"  {b}: no OK to RESET (port reopened later)")
            return "software reset (USB RESET command, NVIC_SystemReset)"
        hub = self.station.get("uhubctl")
        if self.reset_mode == "uhubctl" and hub:
            self.cmd(["uhubctl", "-l", str(hub["location"]), "-p", ",".join(str(p) for p in hub["ports"]),
                      "-a", "cycle", "-d", str(hub.get("off_s", 3))])
            return "uhubctl power cycle"
        for b in [b for b in boards if b != "master"] + ["master"]:
            sn = self.station["boards"][b].get("stlink", "")
            self.cmd(self._fmt(self.station["openocd"]["reset"], serial=sn))
        return "ST-LINK hardware reset (no switchable hub)"

    # --- one session ----------------------------------------------------
    def read_boots(self, ports: dict) -> dict:
        boots = {}
        for n, x in ports.items():
            x.drain()
            for _ in range(int(self.timing.get("boot_tries", 10))):
                x.send("CONFIG?")
                rest = x.wait_for("BOOT", self.timing.get("boot_wait_s", 1.0))
                if rest is not None:
                    boots[n] = kv(rest)
                    break
        return boots

    @staticmethod
    def boot_problems(s: dict, boards: list[str], boots: dict) -> dict:
        """board -> what is wrong with its BOOT header for this session."""
        out = {}
        for n in boards:
            bt = boots.get(n)
            if bt is None:
                out[n] = "no BOOT line"
                continue
            why = []
            if bt.get("stack") != s["stack"]:
                why.append(f"stack={bt.get('stack')}")
            if bt.get("cfg") != s["config"]:
                why.append(f"cfg={bt.get('cfg')}")
            if s.get("git") and bt.get("git") != s["git"]:
                why.append(f"git={bt.get('git')}")
            if n in SLAVE_BOARDS and bt.get("self") != str(SLAVE_BOARDS.index(n)):
                why.append(f"self={bt.get('self')}")
            if (n == "master") != (bt.get("role") == "master"):
                why.append(f"role={bt.get('role')}")
            if why:
                out[n] = ", ".join(why)
        return out

    def manual_flash(self, s: dict, boards: list[str], todo: list[str]):
        lines = [f"    {n:9s} <- {s['firmware'][n]}" for n in todo]
        self.log(f"  flash manually ({s['stack']} {s['config']}):\n" + "\n".join(lines))
        self.prompt("  flash the boards above with ST-LINK, reconnect their USB, then press Enter... ")

    def run_session(self, sidx: int, s: dict, sess_no: int):
        boards = ["master"] + [SLAVE_BOARDS[i] for i in s.get("slaves", [0, 1])]
        self.log(f"session {sidx + 1}/{len(self.plan['sessions'])}: {s['stack']} {s['name']} ({s['config']})")
        sess_dir = self.base / s["stack"] / f"session_{s['name']}"
        sess_dir.mkdir(parents=True, exist_ok=True)
        flashed = {}
        if self.flash_mode == "manual":
            todo = [n for n in boards if self.needs_flash(n, s["firmware"][n])]
            flashed = {n: ("manual" if n in todo else False) for n in boards}
            if todo:
                self.manual_flash(s, boards, todo)
        else:
            flashed = {n: self.flash(n, s["firmware"][n]) for n in boards}
        b = {n: Board(n, self.station["boards"][n]["port"], self.opener, sess_dir / f"{n}.log") for n in boards}
        for x in b.values():
            x.start()
        try:
            boots, reset_kind = {}, ""
            for attempt in range(int(self.timing.get("flash_tries", 3))):
                reset_kind = self.reset(boards, b)
                time.sleep(self.timing.get("after_reset_s", 2.0))
                boots = self.read_boots(b)
                bad = self.boot_problems(s, boards, boots)
                if not bad:
                    break
                self.log("  wrong or missing firmware: " + "; ".join(f"{n}: {w}" for n, w in bad.items()))
                if self.flash_mode != "manual":
                    break
                self.manual_flash(s, boards, list(bad))
            bad = self.boot_problems(s, boards, boots)
            if self.flash_mode == "manual" and not bad:
                for n in boards:
                    self.mark_flashed(n, s["firmware"][n])
            for run in s["runs"]:
                if bad:
                    self.results.append({"session": s["name"], "exp": run["exp"], "ok": False,
                                         "reason": "BOOT: " + "; ".join(f"{n}: {w}" for n, w in bad.items())})
                    continue
                self.run_with_retries(s, run, b, boots, sess_no, reset_kind, flashed)
        finally:
            for x in b.values():
                x.close()

    def run_with_retries(self, s, run, boards, boots, sess_no, reset_kind, flashed):
        name = f"{run['exp']}_{s['config']}_s{sess_no}"
        d = self.base / s["stack"] / name
        for attempt in range(MAX_RETRIES + 1):
            if d.exists():
                fd = self.base / "failed" / s["stack"] / f"{name}_a{attempt}"
                fd.parent.mkdir(parents=True, exist_ok=True)
                shutil.move(str(d), str(fd))
            d.mkdir(parents=True)
            res = self.one_run(d, s, run, boards, boots, reset_kind, flashed, attempt)
            if res["ok"]:
                self.results.append({"session": s["name"], "exp": run["exp"], "dir": str(d), "ok": True,
                                     "attempts": attempt + 1, "capped": res.get("capped", False)})
                return
            self.log(f"    invalid (attempt {attempt + 1}): " +
                     ", ".join(c["name"] for c in res["checks"] if not c["ok"]))
        fd = self.base / "failed" / s["stack"] / f"{name}_a{MAX_RETRIES + 1}"
        fd.parent.mkdir(parents=True, exist_ok=True)
        shutil.move(str(d), str(fd))
        self.results.append({"session": s["name"], "exp": run["exp"], "dir": str(fd), "ok": False,
                             "attempts": MAX_RETRIES + 1})

    def one_run(self, d: Path, s, run, boards, boots, reset_kind, flashed, attempt) -> dict:
        params = dict(run.get("params") or {})
        target = dict(run.get("target") or {})
        params_str, target_str = fmt_list(params), fmt_list(target)
        slaves = [n for n in boards if n != "master"]
        slave_str = {n: fmt_list(slave_params(params, n)) for n in slaves}
        reset_boards = ["mobility"] if "nrst" in params else []
        self.log(f"  run {d.name} attempt {attempt + 1}: RUN {run['exp']} {params_str} {target_str} {run['min_s']} {run['max_s']}")
        for n, x in boards.items():
            x.drain()
            x.set_sink(d / f"{n}.log")
            x.send("CONFIG?")       # BOOT header at the top of every run log
            x.wait_for("BOOT", 2.0)
        started = dt.datetime.now().isoformat(timespec="seconds")
        for n in slaves:
            boards[n].send(f"RUN {run['exp']} {slave_str[n]} - 0 {run['max_s']}")
            boards[n].wait_for("RUN_START", 5.0)
        sal = self.saleae_factory(self.station["saleae"]) if self.saleae_factory else None
        cap_info = None
        if sal:
            sal.start()
        m = boards["master"]
        m.send(f"RUN {run['exp']} {params_str} {target_str} {run['min_s']} {run['max_s']}")

        inj = {n: 0 for n in slaves}
        base = {n: 0 for n in slaves}
        warm_done = {"v": False}
        lock = threading.Lock()

        def watch_slave(n):
            def cb(t, rest):
                if t == "STAT":
                    with lock:
                        inj[n] = int(kv(rest).get("inj", 0))
            return cb

        stop_watch = threading.Event()

        def pump():
            last = -1
            while not stop_watch.is_set():
                for n in slaves:
                    try:
                        t, rest, _ = boards[n].lines.get(timeout=0.1)
                        watch_slave(n)(t, rest)
                    except queue.Empty:
                        pass
                if target.get("ev") and params.get("fdir") in ("s", "both"):
                    with lock:
                        tot = sum(inj[n] - base[n] for n in slaves) if warm_done["v"] else 0
                    if tot != last:
                        m.send(f"EVREMOTE {tot}")
                        last = tot

        th = threading.Thread(target=pump, daemon=True)
        th.start()

        def on_master(t, rest):
            if t == "WARMUP_END":
                with lock:
                    for n in slaves:
                        base[n] = inj[n]
                    warm_done["v"] = True

        timeout = params.get("warm", 30) + run["max_s"] + self.timing.get("end_margin_s", 120)
        end = m.wait_for("RUN_END", timeout, on_line=on_master)
        stop_watch.set()
        th.join(timeout=2)
        for n in slaves:
            boards[n].send("STOP")
        for n in slaves:
            boards[n].wait_for("RUN_END", 5.0)
        if sal:
            try:
                cap_info = sal.stop_and_export(d / "capture")
            finally:
                sal.close()
        time.sleep(self.timing.get("log_settle_s", 0.5))
        for n, x in boards.items():
            x.set_sink(d.parent / f"session_{s['name']}" / f"{n}.log")
        meta = {
            "campaign": self.plan["campaign"], "plan_seed": self.plan.get("seed"), "stack": s["stack"],
            "config": s["config"], "session": s["name"], "exp": run["exp"], "params": params, "target": target,
            "params_str": params_str, "target_str": target_str, "slave_params_str": slave_str,
            "min_s": run["min_s"], "max_s": run["max_s"], "git": s.get("git"), "slaves": slaves,
            "setup": s.get("setup"),
            "reset_boards": reset_boards, "reset_between_sessions": reset_kind, "flashed": flashed,
            "firmware": {n: s["firmware"][n] for n in boards},
            "firmware_sha256": {n: sha256(s["firmware"][n]) for n in boards},
            "boot": boots, "uids": {n: self.station["boards"][n].get("uid") for n in boards if self.station["boards"][n].get("uid")},
            "board_serials": {n: self.station["boards"][n].get("serial") for n in boards},
            "started": started, "ended": dt.datetime.now().isoformat(timespec="seconds"),
            "attempt": attempt + 1, "run_end": kv(end) if end else None, "capture": cap_info,
            "port_reconnects": {n: x.reconnects for n, x in boards.items()},
        }
        (d / "meta.json").write_text(json.dumps(meta, indent=2))
        return validate_run.validate(d, require_capture=sal is not None)

    def run(self):
        per_stack = {}
        setup = None
        for i, s in enumerate(self.plan["sessions"]):
            per_stack[s["stack"]] = per_stack.get(s["stack"], 0) + 1
            if s.get("setup") and s["setup"] != setup:
                setup = s["setup"]
                self.prompt(f"  physical setup for session {s['name']}: {setup}\n  set it up, then press Enter... ")
            self.run_session(i, s, per_stack[s["stack"]])
        report = {"campaign": self.plan["campaign"], "results": self.results,
                  "valid": sum(r["ok"] for r in self.results), "failed": sum(not r["ok"] for r in self.results)}
        (self.base / f"report_{dt.datetime.now():%Y%m%d_%H%M%S}.json").write_text(json.dumps(report, indent=2))
        self.log(f"done: {report['valid']} valid, {report['failed']} failed")
        return report


def print_dry_run(plan, log=print, flash_s: float = 40.0):
    rows = estimate(plan, flash_s)
    total = sum(r["est_s"] for r in rows)
    log(f"campaign {plan['campaign']} (seed {plan.get('seed')}): {len(plan['sessions'])} sessions, {len(rows)} runs, "
        f"{sum(r['flash'] for r in rows)} firmware changes"
        + (" (sessions grouped by firmware)" if plan.get("grouped_by_firmware") else ""))
    for i, r in enumerate(rows, 1):
        log(f"{i:3d} {r['stack']:10s} {r['session']:14s} {r['exp']:6s} {r['config']} "
            f"{'F ' if r['flash'] else '  '}{r['est_s'] / 60:6.1f} min  {r['params']}  {r['target']}")
    log(f"estimated total: {total / 3600:.2f} h")
    return total


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("plan")
    ap.add_argument("--station", default=str(Path(__file__).with_name("station.yaml")))
    ap.add_argument("--out", default="Capturi Saleale/bench")
    ap.add_argument("--dry-run", action="store_true", help="print the run plan and the estimated time only")
    ap.add_argument("--no-saleae", action="store_true", help="run without capture (validation then skips crossval)")
    ap.add_argument("--force-flash", action="store_true")
    ap.add_argument("--only-session", help="run only the session with this name")
    a = ap.parse_args(argv)
    plan = yaml.safe_load(Path(a.plan).read_text())
    if a.only_session:
        plan["sessions"] = [s for s in plan["sessions"] if s["name"] == a.only_session]
    station = yaml.safe_load(Path(a.station).read_text()) if Path(a.station).exists() else {}
    if a.dry_run:
        manual = station.get("flash", "manual" if not station.get("openocd", {}).get("program") else "openocd") == "manual"
        print_dry_run(plan, flash_s=180.0 if manual else 40.0)
        return 0
    r = Runner(plan, station, a.out, saleae_factory=None if a.no_saleae else Saleae, force_flash=a.force_flash)
    rep = r.run()
    return 0 if rep["failed"] == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
