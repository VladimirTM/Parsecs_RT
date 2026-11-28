"""Simulated boards for the runner test: each one speaks the bench_cmd
protocol and answers with the log format of bench/common. The runner reaches
them through FakeSerial (an in-memory serial port, same API subset as
pyserial), so the test needs no pseudo-terminals and behaves the same on
Linux and macOS."""
from __future__ import annotations

import threading
import time

from synth import IDENT, LineWriter, boot, master_run


class FakeSerial:
    """read(n) / write(b) / close() of pyserial, connected to a SimBoard."""

    def __init__(self, board: "SimBoard", timeout=0.2):
        self.board, self.timeout = board, timeout
        self.closed = False

    def read(self, n=1):
        b = self.board
        end = time.monotonic() + (self.timeout or 0)
        with b.cond:
            while not b.out and not self.closed and time.monotonic() < end:
                b.cond.wait(timeout=max(0.0, end - time.monotonic()))
            data, b.out = bytes(b.out[:n]), b.out[n:]
        return data

    def write(self, data):
        if self.closed:
            raise OSError("port closed")
        self.board.feed(data)
        return len(data)

    def close(self):
        self.closed = True
        with self.board.cond:
            self.board.cond.notify_all()


class SimBoard:
    def __init__(self, role, self_idx=0, stack="sim", cfg="C0", git="abc1234", fail_exp=None):
        self.role, self.self_idx, self.stack, self.cfg, self.git = role, self_idx, stack, cfg, git
        self.path = f"sim://{role}{self_idx}"
        self.cond = threading.Condition()
        self.out = bytearray()
        self.inbuf = b""
        self.w = LineWriter()
        self.fail_exp = dict(fail_exp or {})
        self.attempts = {}
        self.samples = []
        self.commands = []
        self.running = False
        self.resets = 0

    def emit(self, start):
        text = "\n".join(self.w.out[start:]) + "\n"
        with self.cond:
            self.out += text.encode()
            self.cond.notify_all()

    def feed(self, data: bytes):
        self.inbuf += data
        while b"\n" in self.inbuf:
            line, self.inbuf = self.inbuf.split(b"\n", 1)
            self.handle(line.decode().strip())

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
        elif tok[0] == "RESET":
            self.w("OK reset")
            self.emit(start)
            self.resets += 1
            self.running = False
            self.w = LineWriter()          # line counter restarts; @0 BOOT is lost (port not open yet)
            self.w.skip(1)
            return
        else:
            self.w(f"ERR unknown command {tok[0]}")
        self.emit(start)

    def start(self):
        pass

    def close(self):
        with self.cond:
            self.cond.notify_all()
