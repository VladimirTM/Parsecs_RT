"""Analytic latency bound of PARSECS_RT on I2C (derivation: bench/ANALYTIC_BOUND.md).

Reads every constant from the source tree (file and line are printed, so the
document's citations can be regenerated), computes the end-to-end latency R
(t_send -> t_recv, application level) for W1 and W2 with k = 0..3
retransmissions and the time to LINK_DOWN, and checks measured values
against the bound.

    python3 analytic_bound.py                      # tables (N = 2, no hot-plug probes)
    python3 analytic_bound.py --slaves 1 --probes  # other configurations
    python3 analytic_bound.py --citations          # constant -> file:line
    python3 analytic_bound.py --check-pe7 <digital.csv> --workload W1 [--retx 0]
    python3 analytic_bound.py --check-log <master log> --workload W2

All times are in master ticks (1 ms). A "round" is one Layer 1 round of one
slave: write 1 byte + Sr + read 1 byte. With N slaves in the round-robin a
slave gets one round every N ticks.
"""
from __future__ import annotations

import argparse
import math
import re
import sys
from dataclasses import dataclass, field
from pathlib import Path

import numpy as np
import pandas as pd

ROOT = Path(__file__).resolve().parents[2]

# name -> (file, regex with one group for the value). The value must be an
# integer literal, or an expression of names defined earlier in this table.
CONSTANTS = [
    ("configTICK_RATE_HZ", "PARSECS_RT_master/Core/Inc/FreeRTOSConfig.h",
     r"#define\s+configTICK_RATE_HZ\s+\(\(TickType_t\)(\d+)\)"),
    ("I2C_CLOCK_HZ", "PARSECS_RT_master/Core/Src/i2c.c", r"hi2c1\.Init\.ClockSpeed\s*=\s*(\d+)"),
    ("SPI_DATA_LENGTH", "PARSECS/PARSECS_Data.h", r"#define\s+SPI_DATA_LENGTH\s+(\d+)"),
    ("DATA_ENCODING_SIZE", "PARSECS/PARSECS_Data.h", r"#define\s+DATA_ENCODING_SIZE\s+(\d+)"),
    ("RAW_RING_BUFFER_SIZE", "PARSECS/PARSECS_Data.h", r"#define\s+RAW_RING_BUFFER_SIZE\s+(\d+)"),
    ("ARQ_MAX_RETRIES", "PARSECS/PARSECS_Data.h", r"#define\s+ARQ_MAX_RETRIES\s+(\d+)U"),
    ("ARQ_RTO_MARGIN_ROUNDS", "PARSECS/PARSECS_Data.h", r"#define\s+ARQ_RTO_MARGIN_ROUNDS\s+(\d+)U"),
    ("ARQ_RTO_ROUNDS", "PARSECS/PARSECS_Data.h", r"#define\s+ARQ_RTO_ROUNDS\s+(\(.*\))\s*$"),
    ("ARQ_RTO_MAX_ROUNDS", "PARSECS/PARSECS_Data.h", r"#define\s+ARQ_RTO_MAX_ROUNDS\s+(\(.*\))\s*$"),
    ("HOTPLUG_REMOVE_FAIL_ROUNDS", "PARSECS/PARSECS_Data.h", r"#define\s+HOTPLUG_REMOVE_FAIL_ROUNDS\s+(\d+)U"),
    ("HOTPLUG_PROBE_PERIOD_TICKS", "PARSECS/PARSECS_Data.h", r"#define\s+HOTPLUG_PROBE_PERIOD_TICKS\s+(\d+)U"),
    ("PARSECS_WIT_PDU_SIZE", "PARSECS/PARSECS_Data.h", r"#define\s+PARSECS_WIT_PDU_SIZE\s+(\w+)"),
    ("PARSECS_WIT_PDU_DATA_SIZE", "PARSECS/PARSECS_Data.h", r"#define\s+PARSECS_WIT_PDU_DATA_SIZE\s+(\(.*\))"),
    ("PARSECS_WIT_FRAME_LENGTH", "PARSECS/PARSECS_Data.h", r"#define\s+PARSECS_WIT_FRAME_LENGTH\s+(\d+)"),
    ("L1_STARTUP_MS", "PARSECS/PARSECS_Layer1.c", r"#define\s+L1_STARTUP_MS\s+(\d+)U"),
]

# Code facts the derivation relies on (cited by file:line, not evaluated).
ANCHORS = [
    ("task loop: LL, HL, app, osDelay(1) (master)", "PARSECS_RT_master/Core/Src/freertos.c", r"PARSECS_LowLevelTask\(\);"),
    ("task loop: LL, HL, app, osDelay(1) (slave)", "PARSECS_RT_slave/Core/Src/freertos.c", r"PARSECS_LowLevelTask\(\);"),
    ("master: one slave per tick, LINKING/ACTIVE only", "PARSECS/PARSECS_LowLevelTask.c", r"hp_state != PARSECS_SLAVE_ABSENT"),
    ("master: a probe tick replaces a normal tick", "PARSECS/PARSECS_LowLevelTask.c", r"PARSECS_LAYER1_Probe\(probe\);"),
    ("job order L3 TX, L2 TX, L1, L2 RX, L3 RX", "PARSECS/PARSECS_LowLevelTask.c", r"PARSECS_TRANSMIT_LAYER3\(&slaves\[i\]\);"),
    ("HL runs every tick for every board", "PARSECS/PARSECS_HighLevelTask.c", r"PARSECS_Protocol_Interface_Task_Slave\(&CORE_TX_Wit_Boards\[i\]\);"),
    ("probe: one tick in HOTPLUG_PROBE_PERIOD_TICKS", "PARSECS/PARSECS_HotPlug.c", r"\+\+probe_ticks < HOTPLUG_PROBE_PERIOD_TICKS"),
    ("master: TX byte peeked at round start", "PARSECS/PARSECS_Layer1.c", r"tx_byte_val = have_tx \? (?:PARSECS_BENCH_TX\()?fault_inject\(PARSECS_RingPeekOne\(&slave->l1_buffer_tx\)\)\)? : DUMMY_BYTE;\n\ttx_consume"),
    ("master: l1_rounds counted at round start", "PARSECS/PARSECS_Layer1.c", r"\t\tslave->l1_rounds\+\+;"),
    ("master: RX byte written by the DMA ISR", "PARSECS/PARSECS_Layer1.c", r"PARSECS_RingWriteOne\(&l1_active_slave->l1_buffer_rx, rx_byte_val\);"),
    ("slave: TX byte peeked at read-address match", "PARSECS/PARSECS_Layer1.c", r"phase = PHASE_TRANSMIT;"),
    ("slave: l1_rounds counted per master read", "PARSECS/PARSECS_Layer1.c", r"slaves\[0\]\.l1_rounds\+\+;"),
    ("L2 TX fills the L1 ring until full", "PARSECS/PARSECS_Layer2.c", r"while\( PARSECS_RingFull\(&slave->l1_buffer_tx\) == false \)"),
    ("ARQ timer starts when the CRC low byte is in the ring", "PARSECS/PARSECS_Layer2.c", r"slave->STATUS_FLAG \|= FG_ARQ_WAIT_ACK;"),
    ("ARQ: retry or LINK_DOWN", "PARSECS/PARSECS_Layer3.c", r"if \(slave->arq_retries < ARQ_MAX_RETRIES\)"),
    ("ARQ: RTO doubles up to ARQ_RTO_MAX_ROUNDS", "PARSECS/PARSECS_Layer3.c", r"slave->arq_rto = \(slave->arq_rto >= \(ARQ_RTO_MAX_ROUNDS / 2U\)\)"),
    ("ARQ: LINK_DOWN", "PARSECS/PARSECS_Layer3.c", r"slave->link_state = PARSECS_LINK_DOWN;"),
    ("ARQ: timer paused while a peer frame is received", "PARSECS/PARSECS_Layer3.c", r"if \(PARSECS_RX_Frame_In_Progress\(slave\)\)"),
    ("ARQ: timeout when elapsed >= rto", "PARSECS/PARSECS_Layer3.c", r"if \(slave->arq_elapsed >= slave->arq_rto\)"),
    ("ARQ: NACK while waiting -> resend, no backoff", "PARSECS/PARSECS_Layer3.c", r"PARSECS_ARQ_Retransmit_Or_Drop\(slave, false\);"),
    ("new DATA only after the previous one is ACKed", "PARSECS/PARSECS_LowLevelAPI.c", r"FG_LL_FTIP \| FG_LL_FTT \| FG_HL_FTTR \| FG_ARQ_WAIT_ACK \| FG_ARQ_RETX"),
    ("WIT header: request OperationControl = BER Null (1 B)", "PARSECS/PARSECS_Protocol.c", r"\t\tBERNullDataEncode\(encoded_ber_data_buffer, &index\);"),
    ("WIT header: response OperationControl = BER Enum (2 B)", "PARSECS/PARSECS_Protocol.c", r"\t\tBEREnumEncode\(OperationControl, encoded_ber_data_buffer, &index\);"),
    ("WIT PDU: 4 B header (type, total, current, length)", "PARSECS/PARSECS_Protocol.c", r"int8_t SPI_WIT_PDU_Encode\("),
    ("W1 request OperationData = BER Null (1 B)", "PARSECS_RT_master/Application/demo_task.c", r"BERNullDataEncode\(ber_tx, &ber_len\)"),
    ("W1 response OperationData = BER Integer (2 B)", "PARSECS_RT_slave/Application/demo_task.c", r"BERIntegerEncode\(\(int8_t\)PARSECS_SLAVE_VALUE"),
]


@dataclass
class Const:
    value: int
    file: str
    line: int
    text: str


def read_constants(root: Path = ROOT) -> dict[str, Const]:
    out: dict[str, Const] = {}
    for name, rel, rx in CONSTANTS:
        lines = (root / rel).read_text(errors="replace").splitlines()
        for i, ln in enumerate(lines, 1):
            m = re.search(rx, ln)
            if m:
                expr = m.group(1)
                expr = re.sub(r"(\d+)U\b", r"\1", expr)
                val = eval(expr, {"__builtins__": {}}, {k: c.value for k, c in out.items()})  # noqa: S307
                out[name] = Const(int(val), rel, i, ln.strip())
                break
        else:
            raise LookupError(f"{name} not found in {rel}")
    return out


def find_anchors(root: Path = ROOT) -> list[tuple[str, str, int]]:
    res = []
    for what, rel, rx in ANCHORS:
        text = (root / rel).read_text(errors="replace")
        m = re.search(rx, text)
        if not m:
            raise LookupError(f"anchor not found: {what} ({rel})")
        res.append((what, rel, text.count("\n", 0, m.start()) + 1))
    return res


# ---------------------------------------------------------------- frames

WIT_HDR_REQ = 13   # Structure(3) 2 + Unsigned src 2 + Unsigned dst 2 + Structure(4) 2 + Enum type 2 + Null 1 + Enum TypeID 2
WIT_HDR_RESP = 14  # same, OperationControl is an Enum (2 B)
PDU_HDR = 4        # WIT PDU: type, TOTAL_SEG, CUR_SEG, PDU_LEN (E_L4, paper eq. 6)


def l2_frames(wit_len: int, c: dict[str, Const]) -> list[int]:
    """L2 frame lengths (SOF..CRC) carrying one WIT frame of wit_len bytes."""
    m = c["PARSECS_WIT_PDU_DATA_SIZE"].value
    enc = c["DATA_ENCODING_SIZE"].value
    n = max(1, math.ceil(wit_len / m))
    sizes = [m] * (n - 1) + [wit_len - m * (n - 1)]
    return [enc + PDU_HDR + s for s in sizes]


WORKLOADS = {
    # name: (WIT request length, WIT response length)
    "W1": (WIT_HDR_REQ + 1, WIT_HDR_RESP + 2),          # GetRequest Null / GetResponse Integer
    "W2": (WIT_HDR_REQ + 997, WIT_HDR_RESP + 997),      # CallRequest 0xFE, 997 B BER, echoed
    # bench adaptor (bench/parsecs/transport.c, feature/bench-parsecs): the 997 B
    # of the bench W2 payload are not BER, so they travel as one BER OctetString
    # (tag 1 B + length 3 B): 1001 B of BER each way
    "W2B": (WIT_HDR_REQ + 1001, WIT_HDR_RESP + 1001),
}


# ---------------------------------------------------------------- model

@dataclass
class Model:
    c: dict[str, Const]
    slaves: int = 2                 # N: slaves in the round-robin
    probes: bool = False            # hot-plug probe ticks (main @ 0bc3885 with empty slots)
    t_slave_ticks: float = 1.0      # T_LL_S / T, slave task period in master ticks
    fault_model: str = "M1"         # M1: legitimate peer frames only; M2: + one false frame <= MTU per wait
    workload: str = "W1"
    wit_req: int | None = None
    wit_resp: int | None = None
    req: list[int] = field(init=False)
    resp: list[int] = field(init=False)

    def __post_init__(self):
        r, s = WORKLOADS[self.workload]
        self.req = l2_frames(self.wit_req or r, self.c)
        self.resp = l2_frames(self.wit_resp or s, self.c)

    # constants
    @property
    def N(self): return self.slaves
    @property
    def L_ack(self): return self.c["DATA_ENCODING_SIZE"].value
    @property
    def mtu(self): return self.c["SPI_DATA_LENGTH"].value + self.c["DATA_ENCODING_SIZE"].value
    @property
    def ring_cap(self): return self.c["RAW_RING_BUFFER_SIZE"].value - 1  # one slot stays free (RingBufFull)

    def rto_waits(self) -> list[int]:
        """Timer waits before retransmission 1..R and before LINK_DOWN (R+1 values)."""
        rto, mx = self.c["ARQ_RTO_ROUNDS"].value, self.c["ARQ_RTO_MAX_ROUNDS"].value
        out = []
        for _ in range(self.c["ARQ_MAX_RETRIES"].value + 1):
            out.append(rto)
            rto = mx if rto >= mx // 2 else 2 * rto
        return out

    def c_nom(self) -> int:
        """Slave turnaround in rounds: last byte in -> first byte of the answer out (two slave ticks)."""
        return math.ceil(2 * self.t_slave_ticks / self.N)

    def c_max(self) -> int:
        return self.c_nom() + 1

    def pause(self) -> int:
        """P: rounds the sender's ARQ timer is frozen in one wait (peer frame being received)."""
        if self.fault_model == "M2":
            return self.mtu - 1
        if self.workload == "W1":
            return max(self.L_ack, self.req[0]) - 1      # slave waits, master may resend the request
        return max(self.L_ack, self.req[-1]) - 1         # slave waits, master may resend its last segment

    @property
    def Q(self) -> int:
        """Rounds of an ACK/NACK already queued in the sender's ring when a frame is resent."""
        return self.L_ack

    def chain(self, worst: bool) -> int:
        """Ticks t_send -> t_recv without errors, before probe ticks are inserted."""
        N, ack = self.N, self.L_ack
        c = self.c_max() if worst else self.c_nom()
        A = (N + 1) if worst else 2
        x = A
        for L in self.req[:-1]:
            x += (L + ack + c) * N                       # segment, slave turnaround, ACK, master turnaround (2)
        x += (self.req[-1] - 1) * N + c * N + ack * N    # last request segment, turnaround, ACK ahead of the answer
        for L in self.resp[:-1]:
            x += (L + ack + c) * N                       # master turnaround (2), ACK, slave turnaround
        x += (self.resp[-1] - 1) * N + N                 # last answer segment, master reads it on its next round
        return x + (1 if worst else 0)                   # epsilon: t_recv later in its tick than t_send

    def with_probes(self, ticks: float, worst: bool) -> float:
        if not self.probes:
            return ticks
        p = self.c["HOTPLUG_PROBE_PERIOD_TICKS"].value
        return ticks + (math.ceil(ticks / (p - 1)) if worst else ticks / (p - 1))

    def retx_cost(self, L: int, j: int, worst: bool = True) -> int:
        """Rounds from the first byte of attempt j-1 to the first byte of retransmission j (j = 1..)."""
        P, Q = (self.pause(), self.Q) if worst else (0, 0)
        return max(0, L - self.ring_cap) + self.rto_waits()[j - 1] + P + Q

    def critical_len(self) -> int:
        return max(self.req + self.resp)

    def R(self, k: int, worst: bool = True) -> float:
        """R with k retransmissions (all on the longest critical frame: RTO grows within a frame)."""
        if k > self.c["ARQ_MAX_RETRIES"].value:
            raise ValueError("more than ARQ_MAX_RETRIES on one frame is LINK_DOWN")
        x = self.chain(worst) + sum(self.retx_cost(self.critical_len(), j, worst) for j in range(1, k + 1)) * self.N
        return self.with_probes(x, worst)

    def link_down(self, L: int, worst: bool = True) -> float:
        """Ticks from the first byte of a DATA frame of L bytes to LINK_DOWN (no ACK ever arrives)."""
        P, Q = (self.pause(), self.Q) if worst else (0, 0)
        w = self.rto_waits()
        n = len(w)
        rounds = n * max(0, L - self.ring_cap) + sum(w) + n * P + (n - 1) * Q
        return self.with_probes(rounds * self.N, worst)

    def paper_bound(self) -> float:
        """Eq. (33) of the PARSECS_RT paper with T_LL_M = N ticks, T_HL_M = 1 tick, x number of segments."""
        return 2 * (self.mtu * self.N + 1) * max(len(self.req), len(self.resp))


# ---------------------------------------------------------------- checks

def check_values(model: Model, values_ms, ks=None, startup_first: bool = True) -> dict:
    """values_ms[i] <= R(ks[i]) for every i (ks defaults to 0). The first value may also carry the
    L1 start-up wait: a request queued before L1_STARTUP_MS waits for Layer 1 to start."""
    import numpy as np
    v = np.asarray(values_ms, dtype=float)
    ks = np.zeros(len(v), dtype=int) if ks is None else np.asarray(ks, dtype=int)
    lim = np.array([model.R(int(k)) for k in ks], dtype=float)
    if startup_first and len(v):
        lim[0] += model.c["L1_STARTUP_MS"].value
    over = v > lim
    ratio = v / lim
    return {"n": int(len(v)), "k_max": int(ks.max()) if len(v) else 0, "max_ms": float(v.max()) if len(v) else None,
            "max_value_over_its_bound": float(ratio.max()) if len(v) else None,
            "exceed": int(over.sum()), "ok": bool(not over.any())}


def pe7_widths(path) -> list[float]:
    sys.path.insert(0, str(Path(__file__).parent))
    from saleae_csv import Digital
    d = Digital.load(path)
    _, w = d.pulses(d.find("PIN_SWITCH", "PE7"))
    return list(w * 1e3)


LOG_RE = re.compile(r"\]\s+(\w+)\s+rx .*rtt=(\d+)ms.*retx=(\d+)")


def log_rtts(path) -> tuple[list[float], list[int]]:
    """rtt values of a legacy master log and k = retransmissions of that board during the request
    (difference of the cumulative retx= counter of the same board)."""
    vals, ks, last = [], [], {}
    for line in Path(path).read_text(errors="replace").splitlines():
        m = LOG_RE.search(line)
        if not m:
            continue
        board, rtt, retx = m.group(1), int(m.group(2)), int(m.group(3))
        vals.append(float(rtt))
        ks.append(retx - last[board] if board in last else 0)
        last[board] = retx
    return vals, ks


def check_pe7_against_log(model: Model, widths, ks) -> dict:
    """PE7 pulses cannot be matched one to one with log lines (the capture starts later), so: every
    pulse <= R(k_max) and no more pulses above R(0) than requests with retransmissions in the log."""
    import numpy as np
    w = np.asarray(widths, dtype=float)
    kmax = max(ks) if ks else 0
    b0, bk = model.R(0), model.R(kmax)
    start = model.c["L1_STARTUP_MS"].value
    above0 = int((w[1:] > b0).sum() + (w[:1] > b0 + start).sum())
    n_retx = int(sum(1 for k in ks if k > 0))
    ok = bool((w[1:] <= bk).all() and (w[:1] <= bk + start).all() and above0 <= n_retx)
    return {"n": int(len(w)), "max_ms": float(w.max()), "above_R0": above0, "requests_with_retx_in_log": n_retx,
            "R0_ms": b0, f"R{kmax}_ms": bk, "ok": ok}


# ---------------------------------------------------------------- wire (I2C table export)


def fcs16(data):
    fcs = 0xFFFF
    for b in data:
        fcs ^= b
        for _ in range(8):
            fcs = (fcs >> 1) ^ 0x8408 if fcs & 1 else fcs >> 1
    return (~fcs) & 0xFFFF


def rounds(df: pd.DataFrame) -> pd.DataFrame:
    """One row per complete round: t (start), slave, mosi, miso."""
    ty = df["type"].to_numpy(); t = df["start_time"].to_numpy(float)
    addr = df["address"].to_numpy(); rd = df["read"].to_numpy(); data = df["data"].to_numpy()
    out = []; cur = None
    for i in range(len(df)):
        k = ty[i]
        if k == "start" and cur is None:
            cur = {"t": t[i]}
        elif k == "address":
            if cur is None: continue
            a = int(str(addr[i]), 16)
            if str(rd[i]).lower() in ("true", "1"):
                cur["raddr"] = a
            else:
                cur["slave"] = a
        elif k == "data" and cur is not None:
            if "raddr" in cur: cur["miso"] = int(str(data[i]), 16)
            else: cur["mosi"] = int(str(data[i]), 16)
        elif k == "stop" and cur is not None:
            if {"slave", "mosi", "miso"} <= cur.keys() and cur.get("raddr") == cur["slave"]:
                out.append(cur)
            cur = None
    return pd.DataFrame(out)


def frames(r: pd.DataFrame, direction: str):
    """L2 frames on one slave's stream; round index = per-slave round number."""
    res = []
    vals = r[direction].to_numpy(); ts = r["t"].to_numpy()
    st = 0
    for i, b in enumerate(vals):
        if st == 0:
            if b == 0x7E:
                fr = {"first": i, "t0": ts[i], "bytes": []}; st = 1
            continue
        fr["bytes"].append(int(b))
        n = len(fr["bytes"])
        if n == 1 and b > 254:
            st = 0; continue
        if n >= 3 and n == fr["bytes"][0] + 5:
            bb = fr["bytes"]; L = bb[0]
            crc = (bb[3 + L] << 8) | bb[4 + L]
            res.append({"first": fr["first"], "last": i, "t0": fr["t0"], "t1": ts[i], "len": L + 6,
                        "seq": bb[1], "type": bb[2], "crc_ok": fcs16(bb[:3 + L]) == crc})
            st = 0
    return pd.DataFrame(res)


def analyse_wire(path):
    df = pd.read_csv(path); df.columns = [c.strip().lower() for c in df.columns]
    df["type"] = df["type"].astype(str).str.lower()
    r_all = rounds(df)
    out = {"rounds": len(r_all)}
    for s, r in r_all.groupby("slave"):
        r = r.reset_index(drop=True)
        m = frames(r, "mosi"); sl = frames(r, "miso")
        names = {0x8C: "DATA", 0x7C: "ACK", 0x7B: "NACK", 0x9B: "CMD"}
        def census(f):
            return {f"{names.get(t, hex(t))} {n} B": int(v) for (t, n), v in f.groupby(["type", "len"]).size().items()}
        info = {"rounds": len(r), "master_frames": census(m), "slave_frames": census(sl),
                "crc_bad": int((~m.crc_ok).sum() + (~sl.crc_ok).sum())}
        tick = np.diff(r["t"].to_numpy())
        info["round_period_ms_median"] = round(float(np.median(tick) * 1e3), 4)
        # turnarounds in rounds, keyed by what triggers them
        def nxt(frs, after, typ=None):
            k = frs[frs["first"] > after]
            if typ is not None: k = k[k["type"].isin(typ)]
            return None if k.empty else k.iloc[0]
        DATA, ACK = 0x8C, 0x7C
        ta = {"slave: DATA in -> ACK out (c)": [], "master: ACK in -> next DATA out": [],
              "master: DATA in -> ACK out": [], "slave: ACK in -> next DATA out (c)": []}
        md = m[m.type == DATA].reset_index(drop=True)
        resent = set(i for i in range(len(md) - 1) if md.seq[i] == md.seq[i + 1])
        for i, f in md.iterrows():
            if i in resent:
                continue      # answered by the ACK of its retransmission
            a = nxt(sl, f["last"], [ACK, 0x7B])
            if a is not None: ta["slave: DATA in -> ACK out (c)"].append(a["first"] - f["last"])
        for _, a in sl[sl.type == ACK].iterrows():
            d = nxt(m, a["last"], [DATA])
            if d is not None and d["first"] - a["last"] < 50:
                ta["master: ACK in -> next DATA out"].append(d["first"] - a["last"])
        for _, f in sl[sl.type == DATA].iterrows():
            a = nxt(m, f["last"], [ACK, 0x7B])
            if a is not None: ta["master: DATA in -> ACK out"].append(a["first"] - f["last"])
        for _, a in m[m.type == ACK].iterrows():
            d = nxt(sl, a["last"], [DATA])
            if d is not None and d["first"] - a["last"] < 50:
                ta["slave: ACK in -> next DATA out (c)"].append(d["first"] - a["last"])
        info["turnaround_rounds"] = {k: {int(a): int(b) for a, b in pd.Series(v).value_counts().sort_index().items()}
                                     for k, v in ta.items() if v}
        # retransmissions: same SEQ DATA sent twice in a row on one stream
        retx = []
        for name, frs in (("master", m), ("slave", sl)):
            d = frs[frs.type == DATA].reset_index(drop=True)
            for i in range(1, len(d)):
                if d.seq[i] == d.seq[i - 1]:
                    retx.append({"by": name, "seq": int(d.seq[i]), "len": int(d.len[i]),
                                 "gap_rounds": int(d["first"][i] - d["first"][i - 1]),
                                 "gap_ms": float((d.t0[i] - d.t0[i - 1]) * 1e3), "t": float(d.t0[i - 1])})
        info["retransmissions"] = retx
        nack = pd.concat([m[m.type == 0x7B].assign(by="master"), sl[sl.type == 0x7B].assign(by="slave")])
        info["nacks"] = [{"by": x.by, "seq": int(x.seq), "t_s": round(float(x.t0), 3)} for x in nack.itertuples()]
        out[f"0x{s:02X}"] = info
    return out


# ---------------------------------------------------------------- report

def tables(c, slaves, probes) -> str:
    out = []
    for wl in WORKLOADS:
        m1 = Model(c, slaves, probes, workload=wl)
        m2 = Model(c, slaves, probes, workload=wl, fault_model="M2")
        out.append(f"{wl}: request frames {m1.req}, response frames {m1.resp}; N={slaves}, probes={probes}")
        out.append(f"  nominal (A=2, c={m1.c_nom()}): {m1.R(0, worst=False):.1f} ms;"
                   f" paper eq. (33): {m1.paper_bound():.0f} ms")
        out.append("  k | bound M1 [ms] | bound M2 [ms]")
        for k in range(0, c["ARQ_MAX_RETRIES"].value + 1):
            out.append(f"  {k} | {m1.R(k):13.0f} | {m2.R(k):13.0f}")
    m = Model(c, slaves, probes)
    out.append(f"RTO waits (rounds): {m.rto_waits()}  ring capacity {m.ring_cap}")
    out.append("LINK_DOWN from the first byte of the frame [ms]: frame | P=Q=0 | M1 | M2")
    w1, w2 = Model(c, slaves, probes, workload="W1"), Model(c, slaves, probes, workload="W2")
    w2m2 = Model(c, slaves, probes, workload="W2", fault_model="M2")
    for label, mod, L in (("W1 request", w1, w1.req[0]), ("W1 response", w1, w1.resp[0]), ("W2 segment (MTU)", w2, w2.mtu)):
        out.append(f"  {label:17s} {L:3d} B | {mod.link_down(L, worst=False):6.0f} | {mod.link_down(L):6.0f} | {w2m2.link_down(L):6.0f}")
    return "\n".join(out)


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--root", default=str(ROOT))
    ap.add_argument("--slaves", type=int, default=2)
    ap.add_argument("--probes", action="store_true", help="hot-plug probe ticks (1 in HOTPLUG_PROBE_PERIOD_TICKS)")
    ap.add_argument("--citations", action="store_true")
    ap.add_argument("--workload", choices=sorted(WORKLOADS), default="W1")
    ap.add_argument("--fault-model", choices=("M1", "M2"), default="M1")
    ap.add_argument("--check-pe7", help="Saleae digital CSV: PE7 pulse widths")
    ap.add_argument("--check-log", help="legacy master log: rtt=<ms> and retx=<n> values")
    ap.add_argument("--check-wire", help="Saleae I2C table export: frame lengths, turnarounds, retransmissions")
    a = ap.parse_args(argv)
    c = read_constants(Path(a.root))
    if a.citations:
        for n, k in c.items():
            print(f"{n:28s} {k.value:6d}  {k.file}:{k.line}")
        for what, rel, line in find_anchors(Path(a.root)):
            print(f"{what:55s} {rel}:{line}")
        return 0
    rc = 0
    if a.check_wire:
        import pprint
        pprint.pprint(analyse_wire(a.check_wire), width=120)
        return 0
    if a.check_pe7 or a.check_log:
        m = Model(c, a.slaves, a.probes, workload=a.workload, fault_model=a.fault_model)
        print(f"{a.workload} N={a.slaves} probes={a.probes} {a.fault_model}: nominal {m.R(0, worst=False):.1f} ms, "
              + ", ".join(f"R{k}={m.R(k):.0f}" for k in range(4)))
        vals, ks = log_rtts(a.check_log) if a.check_log else ([], [])
        if a.check_log:
            r = check_values(m, vals, ks)
            print(f"log rtt: {r}")
            rc |= 0 if r["ok"] else 1
        if a.check_pe7:
            r = check_pe7_against_log(m, pe7_widths(a.check_pe7), ks)
            print(f"PE7: {r}")
            rc |= 0 if r["ok"] else 1
        return rc
    print(tables(c, a.slaves, a.probes))
    return 0


if __name__ == "__main__":
    sys.exit(main())
