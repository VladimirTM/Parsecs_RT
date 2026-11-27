"""Simulated boards on pseudo-terminals for the runner test: each one speaks
the bench_cmd protocol and answers with the log format of bench/common."""
from __future__ import annotations

import os
import threading
import tty

from synth import IDENT, LineWriter, boot, master_run


class SimBoard(threading.Thread):
    def __init__(self, role, self_idx=0, stack="sim", cfg="C0", git="abc1234", fail_exp=None):
        super().__init__(daemon=True)
        self.role, self.self_idx, self.stack, self.cfg, self.git = role, self_idx, stack, cfg, git
        self.mfd, self.sfd = os.openpty()
        tty.setraw(self.sfd)
        self.path = os.ttyname(self.sfd)
        self.w = LineWriter()
        self.fail_exp = dict(fail_exp or {})
        self.attempts = {}
        self.samples = []
        self.commands = []
        self.running = False
        self.alive = True

    def emit(self, start):
        text = "\n".join(self.w.out[start:]) + "\n"
        os.write(self.mfd, text.encode())

    def handle(self, line):
        self.commands.append(line)
        tok = line.split()
        if not tok:
            return
        start = len(self.w.out)
        if tok[0] == "CONFIG?":
            boot(self.w, self.role, self.stack, self.cfg, self.git, self.self_idx)
        elif tok[0] == "RUN" and len(tok) == 6:
            exp, params, target = tok[1], tok[2], tok[3]
            if self.role == "master":
                n = int(dict(kv.split("=") for kv in target.split(","))["n"]) if target != "-" else 10
                k = self.attempts.get(exp, 0)
                self.attempts[exp] = k + 1
                fail = k < self.fail_exp.get(exp, 0)
                self.samples = master_run(self.w, exp=exp, params=params, target=target, min_s=int(tok[4]),
                                          max_s=int(tok[5]), n_per_slave=n, warm=2,
                                          seq0=len(self.commands) * 1000)
                if fail:
                    del self.w.out[start + 5]       # a lost S line
            else:
                ok = 1 if f"id={IDENT[self.self_idx]}" in params else 0
                self.w(f"RUN_START exp={exp} params={params} target={target} min_s=0 max_s={tok[5]} id_ok={ok} t=1")
                self.w("STAT inj=0 bytes=0 req=1 reqbad=0")
                self.running = True
        elif tok[0] == "STOP":
            if self.running:
                self.w("RUN_END n=1 ev=0 reason=stop reqbad=0 drop_e=0 t=2")
                self.running = False
            else:
                self.w("OK idle")
        elif tok[0] == "EVREMOTE":
            return
        else:
            self.w(f"ERR unknown command {tok[0]}")
        self.emit(start)

    def run(self):
        buf = b""
        while self.alive:
            try:
                chunk = os.read(self.mfd, 1024)
            except OSError:
                return
            buf += chunk
            while b"\n" in buf:
                line, buf = buf.split(b"\n", 1)
                self.handle(line.decode().strip())

    def close(self):
        self.alive = False
        for fd in (self.mfd, self.sfd):
            try:
                os.close(fd)
            except OSError:
                pass
