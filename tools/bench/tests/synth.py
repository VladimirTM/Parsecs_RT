"""Synthetic bench logs and Saleae exports with known content, in the exact
format written by bench/common (used by the tests and by the simulated boards)."""
from __future__ import annotations

from pathlib import Path

import numpy as np

CPU_HZ = 168_000_000
IDENT = {0: 42, 1: 43, 2: 44}


class LineWriter:
    def __init__(self, start=0):
        self.no = start
        self.out = []

    def __call__(self, text):
        self.out.append(f"@{self.no} {text}")
        self.no += 1

    def skip(self, n=1):
        self.no += n

    def text(self):
        return "\n".join(self.out) + "\n"


def boot(w: LineWriter, role, stack="sim", cfg="C0", git="abc1234", self_idx=0, uid="003600413438510f33383731"):
    w(f'BOOT role={role} stack={stack} cfg={cfg} git={git} uid={uid} self={self_idx} cpu_hz=168000000 '
      f'tick_hz=1000 cc="12.3.1 20231009" flags="-O2 -DBENCH"')


def master_run(w: LineWriter, exp="E1", params="w=1,slaves=3", target="n=100", min_s=0, max_s=600,
               n_per_slave=100, slaves=(0, 1), rtt_us=None, warm=5, t0_s=70.0, pause_ms=10,
               reason="target", seq0=0, events=(), drop_s=0, statuses=None, rng=None):
    """Writes RUN_START .. RUN_END; returns the list of samples
    (seq, slave, work, status, t_send, t_recv) in cycles."""
    rng = rng or np.random.default_rng(1)
    if rtt_us is None:
        rtt_us = lambda k, sl: 114100.0 + rng.normal(0, 30)   # noqa: E731
    t = t0_s
    w(f"RUN_START exp={exp} params={params} target={target} min_s={min_s} max_s={max_s} p_ppb=0 fseed=1 t={int(t * CPU_HZ)}")
    samples = []
    seq = seq0
    total = (warm + n_per_slave)
    for c in range(total):
        if c == warm:
            w(f"WARMUP_END seq={seq} t={int(t * CPU_HZ)}")
        for sl in slaves:
            r = rtt_us(c, sl)
            ts = int(t * CPU_HZ)
            tr = ts + int(round(r * 168))
            st = 0 if statuses is None else statuses(c, sl)
            samples.append((seq, sl, 1, st, ts, tr))
            w(f"S {seq} {sl} 1 {st} {ts} {tr}")
            seq += 1
            t = tr / CPU_HZ + 20e-6
        t += pause_ms / 1000.0
    for typ, ts, arg in events:
        w(f"F {typ} {ts} {arg}")
    w("RES cpu_permille=310 heap_min=4096 total_cyc=1000")
    n = n_per_slave
    w(f"RUN_END n={n} ev={len(events)} reason={reason} n0={n} n1={n if 1 in slaves else 0} n2=0 pass={n * len(slaves)} "
      f"fail=0 corrupt=0 late=0 drop_s={drop_s} drop_e=0 cycles={total} t={int(t * CPU_HZ)}")
    return samples


def slave_run(w: LineWriter, exp="E1", params="id=42", id_ok=1, req=100):
    w(f"RUN_START exp={exp} params={params} target=- min_s=0 max_s=600 id_ok={id_ok} t=1")
    w(f"STAT inj=0 bytes=0 req={req} reqbad=0")
    w("RES cpu_permille=100 heap_min=4096 total_cyc=1000")
    w(f"RUN_END n={req} ev=0 reason=stop reqbad=0 drop_e=0 t=2")


def digital_csv(path: Path, samples, run_window=None, channels=("PE7", "PE14", "PE8"), noise_us=0.0, rng=None,
                extra_pulse=False):
    """Logic 2 style digital export with PE7 pulses = the samples' RTT and one PE14 pulse."""
    rng = rng or np.random.default_rng(2)
    ev = []   # (time, channel, value)
    for (_, _, _, _, ts, tr) in samples:
        a, b = ts / CPU_HZ, tr / CPU_HZ
        e = rng.normal(0, noise_us * 1e-6) if noise_us else 0.0
        ev += [(a, "PE7", 1), (b + e, "PE7", 0)]
        if "PE8" in channels:
            ev += [(a + 1e-4, "PE8", 1), (a + 1e-4 + 20e-6, "PE8", 0)]
    if samples:
        lo = samples[0][4] / CPU_HZ - 0.5
        hi = samples[-1][5] / CPU_HZ + 0.5
        if run_window is None:
            run_window = (lo, hi)
    if run_window:
        ev += [(run_window[0], "PE14", 1), (run_window[1], "PE14", 0)]
        if extra_pulse:
            ev += [(run_window[1] + 0.1, "PE14", 1), (run_window[1] + 0.2, "PE14", 0)]
    ev.sort()
    state = {c: 0 for c in channels}
    rows = [(ev[0][0] - 1.0 if ev else 0.0, dict(state))]
    for t, ch, v in ev:
        state[ch] = v
        rows.append((t, dict(state)))
    with open(path, "w") as f:
        f.write("Time [s]," + ",".join(channels) + "\n")
        for t, s in rows:
            f.write(f"{t:.9f}," + ",".join(str(s[c]) for c in channels) + "\n")


def run_dir(d: Path, n=100, stack="sim", cfg="C0", git="abc1234", exp="E1", params="w=1,slaves=3",
            target="n=100", slaves=("comm", "mobility"), **kw):
    """A complete valid run directory (logs, capture, meta.json); kw goes to master_run."""
    import json
    d.mkdir(parents=True, exist_ok=True)
    w = LineWriter(start=17)
    boot(w, "master", stack, cfg, git, 0)
    samples = master_run(w, exp=exp, params=params, target=target, n_per_slave=n, **kw)
    (d / "master.log").write_text("heartbeat 1\n" + w.text())
    sp = {}
    for i, b in enumerate(slaves):
        ws = LineWriter(start=3)
        boot(ws, "slave", stack, cfg, git, i)
        sp[b] = f"id={IDENT[i]}"
        slave_run(ws, exp=exp, params=sp[b])
        (d / f"{b}.log").write_text(ws.text())
    (d / "capture").mkdir(exist_ok=True)
    digital_csv(d / "capture" / "digital.csv", samples)
    meta = {"stack": stack, "config": cfg, "git": git, "exp": exp, "params_str": params, "target_str": target,
            "slave_params_str": sp, "slaves": list(slaves), "reset_boards": []}
    (d / "meta.json").write_text(json.dumps(meta))
    return samples
