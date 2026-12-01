# Analytic latency bound of PARSECS_RT on I2C

Upper bound of the end-to-end latency `R = t_recv - t_send` (application
level, master clock) for the bench workloads W1 and W2 with k = 0…3
retransmissions, and of the time until a link is declared `LINK_DOWN`.
Written before the pilot (plan §4.4, phase 1b) so that the pilot and the final
campaign can test H2a: *no measured latency exceeds the bound*.

Everything below is computed by `tools/bench/analytic_bound.py`, which reads the
constants from the source tree (so a changed constant changes the numbers) and
checks captures against the bound:

```
python3 tools/bench/analytic_bound.py                       # tables, N = 2, no probes
python3 tools/bench/analytic_bound.py --slaves 1 --probes   # other configurations
python3 tools/bench/analytic_bound.py --citations           # constant -> file:line
make -C tools/bench check-bound DATA7=<date_noi_7> DATA8=<date_noi_8>
```

Code version: `main` @ `0bc3885` (= `PARSECS/` on `feature/bench-common`).

## 1. Constraints of the paper and how they map to the I2C port

Stangaciu et al., *Internet of Things* 25 (2024) 101139, §4:

| Paper | Meaning in the paper | I2C port |
|---|---|---|
| (26) `T_LL_S ≤ T_LL_M / 2` | slave low-level task at least twice as fast as the master polls it | the master serves **one slave per tick** (round-robin), so a slave is polled every `T_R = N·T` (N slaves in the round-robin, T = 1 ms). With `T_LL_S = T = 1 ms`: N = 2 → `1 ≤ 2/2`, holds **with equality**; N = 3 holds; **N = 1 violates it** |
| (28), (29) `T_HL ≤ 6·T_LL` | high level reads every frame | HL runs every tick for every board, `T_HL = T`: holds on both sides |
| (4) `MTU_L2 = 254 + 6 = 260 B` | longest L2 frame | unchanged |
| (32), (33) `L_MAX = 2·(MTU_L2·T_LL_M + T_HL_M)`, × segments | worst one-way / request-response latency, no losses | with `T_LL_M := N·T`, `T_HL_M := T`: **1042 ms** (W1), **5210 ms** (W2, 5 segments) for N = 2 |

Eq. (33) is safe for the cases measured here but has no ARQ: it ignores the
ACK frames that gate every segment (stop-and-wait) and every retransmission.
It is 9× too loose for W1 and says nothing about losses (the paper assumes
none, §6.3). The rest of this document refines it with the actual frame
lengths, the per-hop pipeline of the implementation and the ARQ.

Why (26) matters here: a slave needs **two of its ticks** to turn a received
frame into its answer (tick 1: L2 RX + L3 RX see the last byte and set
`FG_ACK`; tick 2: L3 TX + L2 TX put the ACK in the L1 ring, §3.3). With
`T_LL_S ≤ T_R / 2` those two ticks fit between two polls, so the slave answers
on the **next** round. With N = 1 it needs two rounds. The measured captures
show the one-round turnaround on every frame (§7).

## 2. Constants (from the code)

`--citations` regenerates this table.

| Symbol | Value | Source |
|---|---|---|
| T (tick, both boards) | 1 ms | `configTICK_RATE_HZ` 1000, `PARSECS_RT_master/Core/Inc/FreeRTOSConfig.h:69`; `osDelay(1)` after `PARSECS_LowLevelTask(); PARSECS_Protocol_Interface_Task(); MyDemoTask();`, `PARSECS_RT_master/Core/Src/freertos.c:210-213` (slave: same lines in `PARSECS_RT_slave/Core/Src/freertos.c`) |
| I2C clock | 400 kHz | `PARSECS_RT_master/Core/Src/i2c.c:43` (one round ≈ 107 µs ≪ T) |
| N_MAX, L2 data | 254 B | `SPI_DATA_LENGTH`, `PARSECS/PARSECS_Data.h:112` |
| E_L2 = L_ack (ACK/NACK frame) | 6 B | `DATA_ENCODING_SIZE`, `PARSECS/PARSECS_Data.h:128` |
| L1 ring | 16 slots → **C = 15 bytes** | `RAW_RING_BUFFER_SIZE`, `PARSECS/PARSECS_Data.h:129`; full test `RingBufFull` (`PARSECS/PARSECS_Port.h:24`, one slot stays free; confirmed by the 315-round retransmission gap in §7) |
| ARQ retries | 3 | `ARQ_MAX_RETRIES`, `PARSECS/PARSECS_Data.h:154` |
| RTO₀ | 70 rounds = 2·16 + 6 + 32 | `ARQ_RTO_ROUNDS`, `PARSECS/PARSECS_Data.h:156` (`ARQ_RTO_MARGIN_ROUNDS` 32, line 155) |
| RTO_max | 280 rounds | `ARQ_RTO_MAX_ROUNDS`, `PARSECS/PARSECS_Data.h:157` |
| RTO doubling | 70 → 140 → 280 → 280 | `PARSECS/PARSECS_Layer3.c:55` (`rto >= MAX/2 ? MAX : 2·rto`) |
| M_MAX, WIT PDU data | 250 B | `PARSECS_WIT_PDU_DATA_SIZE`, `PARSECS/PARSECS_Data.h:300` |
| E_L4, WIT PDU header | 4 B | `SPI_WIT_PDU_Encode`, `PARSECS/PARSECS_Protocol.c:425` |
| WIT frame header | 13 B request, 14 B response | `PARSECS/PARSECS_Protocol.c:1002-1016` (OperationControl: BER Null 1 B at 1010, BER Enum 2 B at 1014) |
| L1 start-up | 100 ms | `L1_STARTUP_MS`, `PARSECS/PARSECS_Layer1.c:91` |
| Probe period (hot-plug) | 1 tick in 20 | `HOTPLUG_PROBE_PERIOD_TICKS`, `PARSECS/PARSECS_Data.h:185`; `PARSECS/PARSECS_HotPlug.c:131`; the probe tick replaces a normal tick, `PARSECS/PARSECS_LowLevelTask.c:51` |
| Removal after AF rounds | 24 rounds | `HOTPLUG_REMOVE_FAIL_ROUNDS`, `PARSECS/PARSECS_Data.h:184` |

Code facts used by the derivation:

| Fact | Where |
|---|---|
| master: one LINKING/ACTIVE slave per tick; job order L3 TX → L2 TX → L1 → L2 RX → L3 RX | `PARSECS/PARSECS_LowLevelTask.c:59-65` |
| HL runs every tick for every board (after LL, before the app) | `PARSECS/PARSECS_HighLevelTask.c:34` |
| master: TX byte peeked at round start, `l1_rounds++` at round start | `PARSECS/PARSECS_Layer1.c:300`, `:309` |
| master: RX byte enters the ring in the DMA ISR (~107 µs after the tick), so L2 RX sees it on the slave's **next** round | `PARSECS/PARSECS_Layer1.c:367` |
| slave: TX byte peeked at read-address match (~77 µs into the round), `l1_rounds++` per master read | `PARSECS/PARSECS_Layer1.c:717`, `:763` |
| L2 TX fills the L1 ring until full | `PARSECS/PARSECS_Layer2.c:36` |
| ARQ timer starts when the last CRC byte is written to the ring | `PARSECS/PARSECS_Layer2.c:119` |
| ARQ timer frozen while a peer frame is being received | `PARSECS/PARSECS_Layer3.c:81` |
| timeout when `elapsed ≥ rto` → resend (backoff) or, after 3 resends, `LINK_DOWN` | `PARSECS/PARSECS_Layer3.c:93`, `:50`, `:62` |
| NACK while waiting → resend at once, no backoff | `PARSECS/PARSECS_Layer3.c:192` |
| a new DATA frame is accepted only after the previous one is ACKed (stop-and-wait across segments) | `PARSECS/PARSECS_LowLevelAPI.c:23` |
| W1 request data = BER Null (1 B), response = BER Integer (2 B) | `PARSECS_RT_master/Application/demo_task.c:160`, `PARSECS_RT_slave/Application/demo_task.c:418` |

## 3. Assumptions

- **A1** Every 1 ms tick, `myTestTask` (master and slaves) runs to completion before the next tick (no overrun, no preemption long enough to skip a tick).
- **A2** `t_send` and `t_recv` are taken at the application position of the loop (where `MyDemoTask()` is; `bench_app_tick()` replaces it, `bench/README.md` step 5), so both lie in `[tick start, tick start + T)`.
- **A3** The slave application answers in the tick in which the request is delivered. (There is slack: the answer only has to be queued before the 6-byte ACK in front of it has left, i.e. within `(L_ack − 1)·N − 1` ticks.)
- **A4** One request outstanding per slave, and the master's ACK of the previous answer to that slave has left the ring before the next request: with N = 1 it takes `(2 + L_ack)·N` = 8 ticks, less than the 10 ms bench pause; with N ≥ 2 the other slave's request lies in between.
- **A5** The round of every polled slave completes within the tick (no L1 timeout/resync on the slave under test; for E5, resyncs caused by the reset slave are assumed not to skip rounds of the healthy one).
- **A6** No bus hold during a request (the demo/bench hold is in the cycle pause).
- **A7 (fault model)** M1: while the sender waits for an ACK, the only frames it receives are legitimate peer frames (ACK/NACK, or a retransmission of the peer's own DATA). M2: in addition, at most one *false* frame per wait (a corrupted SOF/LEN that makes L2 RX consume up to `MTU_L2` bytes). Without A7 the pause of the ARQ timer (§5) is still finite but depends on everything the peer sends during the wait.

A1, A5 and A6 are exactly what E4 (holds), E5 (reset) and E6 (higher-priority CPU load) stress, so in those experiments an excess over the bound measures how much the assumption was violated, which is the point of those experiments.

## 4. Error-free latency (k = 0)

Units: master ticks (T = 1 ms); a *round* is one round of the slave under
test, `T_R = N·T`.

Frame lengths (L2 = 6 + 4 + WIT PDU data):

| Workload | WIT request | WIT response | L2 request frames | L2 response frames |
|---|---|---|---|---|
| W1 GetRequest TypeID 0x01 | 13 + 1 = 14 B | 14 + 2 = 16 B | 24 | 26 |
| W2 CallRequest 0xFE, 997 B BER echoed | 13 + 997 = 1010 B | 14 + 997 = 1011 B | 4 × 260 + 20 | 4 × 260 + 21 |

(The W2 adaptor of phase 2 must keep these sizes or the script must be rerun
with its actual WIT lengths: each extra byte of the last segment costs N ms.)

Terms of the critical path:

| Term | Value (ticks) | Why |
|---|---|---|
| A: `t_send` → first request byte | 2 … N+1 | HL encodes in the next tick (after LL); L3 TX loads on the slave's next round after that |
| one frame of L bytes | (L − 1)·N from first to last byte | 1 byte per round, the L1 ring never runs empty (L2 TX refills before L1) |
| c: slave turnaround (last byte in → first byte of ACK out) | c·N, c = ⌈2·T_LL_S / T_R⌉ (1 for N ≥ 2, 2 for N = 1) | two slave ticks, see §1; the answer DATA is queued behind its ACK |
| master turnaround (ACK in → next DATA out; DATA in → ACK out) | 2·N | the byte of a round is processed on the next round, L3 TX acts on the round after |
| E: last answer byte → `t_recv` | N | master L2/L3 RX on the next round, HL and app in the same tick |
| ε: `t_recv` later in its tick than `t_send` | < 1 | A2 |

Chain (request segments `q₁…q_S`, response segments `r₁…r_S'`):

```
R₀ = A + Σ_{i<S} (q_i + L_ack + c)·N + (q_S − 1)·N + c·N + L_ack·N
       + Σ_{j<S'} (r_j + L_ack + c)·N + (r_S' − 1)·N + N + ε
```

Each `(L + L_ack + c)·N` term is one stop-and-wait step: the segment, the
peer's turnaround, its ACK and the turnaround back. For W1 it reduces to
`A + (q − 1)N + cN + (L_ack + r − 1)N + N + ε`.

**Nominal** (A = 2, c = c_nom, ε = 0, what a run with fixed phases gives) and
**bound** (A = N + 1, c = c_nom + 1 as margin for the sub-tick timing of §1,
ε = 1):

| N = 2, no probes | nominal | bound R₀ | measured |
|---|---|---|---|
| W1 | 2 + 46 + 2 + 62 + 2 = **114 ms** | **118 ms** | 114.100–114.119 ms (`date_noi_7`) |
| W2 | 2 + 2136 + 38 + 2 + 12 + 2136 + 40 + 2 = **4368 ms** | **4388 ms** | 4367.8 ms (`date_noi_8`) |

The +1 on c is not observed (c = 1 on all 2 × 365 W1 and 2 × 230 W2
exchanges): the slave's second tick finishes ~23 µs before the master's read
address phase (write ends ~53 µs, read address ~77 µs into the round), so a
slave tick delayed by more than that (an ISR, a higher-priority task) would
push the answer one round later. The bound keeps it.

## 5. Retransmissions (k = 1…3)

ARQ timer (stop-and-wait, per slave, in rounds of that slave):

- starts when the last byte of the DATA frame is written into the L1 ring, i.e. `(L − C)⁺` rounds after the frame's first byte went out (C = 15);
- counts rounds only while no peer frame is being received (pause P);
- fires at `elapsed ≥ rto_j`, `rto = 70, 140, 280` before resend 1, 2, 3 and `280` before `LINK_DOWN`;
- a NACK received while waiting resends immediately without doubling, so it can only make the resend earlier and the next waits shorter: the timeout path is the worst case;
- the resent frame may wait behind one ACK/NACK already in the ring (Q = L_ack = 6 rounds).

Cost of the j-th retransmission of a frame of L bytes (first byte of attempt
j−1 → first byte of attempt j):

```
Δ_j(L) = ((L − C)⁺ + rto_j + P + Q)·N
```

After the successful attempt the chain of §4 continues unchanged, so
`R_k = R₀ + Σ Δ_j`. The worst placement of k retransmissions is all on the
longest critical frame (the RTO grows only within one frame; ≥ 4 on one frame
is `LINK_DOWN`). Critical frames: W1 request and response (a lost request ACK
is not critical, the answer still arrives); W2 every segment and every ACK of
a non-final segment.

P (rounds the sender's timer is frozen during one wait):
- **M1**: the longest legitimate peer frame − 1. W1: 23 (the slave waits for the ACK of its answer while the master resends its 24-byte request). W2: 19 (the slave waits while the master resends its 20-byte last segment).
- **M2**: `MTU_L2 − 1 = 259` (one false frame per wait).

Bound, N = 2, no probes (ms):

| k | W1 M1 | W1 M2 | W2 M1 | W2 M2 |
|---|---|---|---|---|
| 0 | 118 | 118 | 4388 | 4388 |
| 1 | 338 | 810 | 5068 | 5548 |
| 2 | 698 | 1642 | 5888 | 6848 |
| 3 | 1338 | 2754 | 6988 | 8428 |

Measured check of the term: in `date_noi_8` the master resent DATA 73
(260 B) to comm; first byte to first byte = **315 rounds = (260 − 15) + 70**
(P = Q = 0), and that request took 4997.8 ms = 4367.8 + 630.

Consequence for the application timeouts: W1 times out at 2000 ms. Under M1
`R₃ = 1338 ms`, so the application never gives up before the stack does;
under M2 `R₃ = 2754 ms`, so a request that the stack would still deliver can be
reported `FAIL` by the application. W2 (15 000 ms) is safe in both.

## 6. Time to LINK_DOWN

From the first byte of a DATA frame that is never ACKed to `link_state =
LINK_DOWN`: four attempts, four full waits (`Σ rto = 70 + 140 + 280 + 280 =
770` rounds):

```
T_LD(L) = (4·(L − C)⁺ + 770 + 4·P + 3·Q)·N
```

| Frame | P = Q = 0 | M1 | M2 |
|---|---|---|---|
| W1 request, 24 B | 1612 ms | 1832 ms | 3720 ms |
| W1 response, 26 B | 1628 ms | 1848 ms | 3736 ms |
| W2 segment / any frame, 260 B (MTU) | **3500 ms** | 3688 ms | 5608 ms |

The "~1.5 s" in the documentation is the timer part alone (770 × 2 ms =
1540 ms). With hot-plug a slave that stops answering its address is taken out
earlier, after 24 AF rounds in a row (48 ms for N = 2, plus probe ticks); that
path counts only AF, so a slave whose rounds end in timeouts or bus errors is
detected by the ARQ (this table) or not at all if no DATA is pending.

## 7. Other configurations (hot-plug probes, E7)

On `main` with hot-plug, while some of the 7 slots are empty one tick in 20 is
a probe and serves nobody: a chain of X ticks takes at most `X + ⌈X/19⌉`
(nominal `X·20/19`). Bound R_k in ms (M1 / M2):

| Config | W1 nominal | W1 k=0 | k=1 | k=2 | k=3 | W2 nominal | W2 k=0 | k=1 | k=2 | k=3 |
|---|---|---|---|---|---|---|---|---|---|---|
| N=2, no probes (`584d904`, E1-HP) | 114 | 118 | 338 / 810 | 698 / 1642 | 1338 / 2754 | 4368 | 4388 | 5068 / 5548 | 5888 / 6848 | 6988 / 8428 |
| N=2, probes (`0bc3885`, pilot E1–E6) | 120.0 | 125 | 356 / 853 | 735 / 1729 | 1409 / 2899 | 4597.9 | 4619 | 5335 / 5840 | 6198 / 7209 | 7356 / 8872 |
| N=1, probes (E7) | 62.1 | 65 | 180 / 429 | 370 / 867 | 707 / 1452 | 2309.5 | 2320 | 2678 / 2931 | 3110 / 3615 | 3689 / 4447 |
| N=3, probes (E7) | 178.9 | 186 | 533 / 1278 | 1102 / 2592 | 2112 / 4348 | 6895.8 | 6928 | 8002 / 8759 | 9296 / 10812 | 11033 / 13307 |

The hot-plug nominal values match the earlier captures: 120 ms with 2 boards
and 62 ms with one (`date_noi_9`, `date_noi_11`, `date_noi_12`). With N = 3
and k = 3, W1 exceeds the 2000 ms application timeout already under M1.

## 8. Verification on `date_noi_7` and `date_noi_8`

`make -C tools/bench check-bound DATA7=… DATA8=…` (also
`tests/test_analytic_bound.py` with `BENCH_DATE_NOI_7/8`):

| Capture | Workload, config | Samples | Max measured | Bound | Max / bound | Over bound |
|---|---|---|---|---|---|---|
| `date_noi_7` (`eee961c`, no hot-plug) | W1, N = 2 | 729 PE7 pulses (k = 0) | 114.119 ms | R₀ = 118 ms | 0.967 | 0 |
| | | first pulse after boot | 202.12 ms | R₀ + `L1_STARTUP_MS` = 218 ms | 0.927 | 0 |
| | | 235 log `rtt` (all `retx` 0) | 114 ms | 118 ms | 0.966 | 0 |
| `date_noi_8` (`517aac9`, no hot-plug) | W2, N = 2 | 44 PE7 pulses (k = 0) | 4367.8 ms | R₀ = 4388 ms | 0.995 | 0 |
| | | 1 PE7 pulse (k = 1) | 4997.8 ms | R₁ = 5068 ms (M1) | 0.986 | 0 |
| | | 47 log `rtt` (k from the `retx=` counter) | 4998 ms (first 4456 ms) | R_k (+ start-up for the first) | 0.995 | 0 |

**No measured value exceeds the bound.**

The model terms were also checked on the wire (I2C table, `--check-wire`):

| Term | Model | `date_noi_7` | `date_noi_8` |
|---|---|---|---|
| frame lengths | 24 / 26 / 6 (W1); 260, 20 / 260, 21 / 6 (W2) | 365 × each, per slave | 92 × 260 + 23 × 20 out, 92 × 260 + 23 × 21 back, per slave |
| A (`t_send` → first byte) | 2 ticks | 1.9 ms on 729 requests (89.9 ms on the one before L1 start-up) | 1.9 ms on all 45 |
| c (slave: DATA in → ACK out) | 1 round | 1 on all 730 | 1 on all 229 not resent |
| slave: ACK in → next DATA out | 1 round (c) | — | 1 on all 184 |
| master: DATA in → ACK out, ACK in → next DATA | 2 rounds | 2 on all 730 | 2 on all 230 / 184 |
| E (last answer byte → `t_recv`) | N = 2 ticks | 2.2 ms on all | 2.2 ms on all |
| retransmission gap | (L − 15) + rto₁ = 315 rounds | — | 315 rounds (629.96 ms), DATA 73 to comm |
| CRC errors | — | 0 | 0 |

The NACK from comm at 132.145 s (SEQ 72, while DATA 73 was still being sent)
arrived before the master's ARQ timer had started (the tail of DATA 73 was not
yet in the ring), so it was ignored and the resend came from the timeout,
which is the worst-case path the bound assumes.

## 9. Use in the pilot and the campaign (H2a)

- Per request, the bound is `R_k` with k = the retransmissions on that slave's link during the request (difference of the stack counter around the request), for the configuration of the run (N, probes). The first minute and the warm-up are excluded anyway; the first request after boot may also carry `L1_STARTUP_MS`.
- Report `max observed / R_k` (tightness) per experiment and the number of values above `R_k` (H2a: 0). Values above the M1 bound but below M2 point to a false frame (A7) and are listed separately; values above M2 mean an assumption of §3 did not hold in that run (expected only in E4–E6, which break A1/A5/A6 on purpose).
- E7 uses the N = 1 / N = 3 rows; E10 (80 kHz) does not change the bound as long as a round still fits in the tick (≈ 0.5 ms at 80 kHz), and the round-trip should stay at the same tick counts.
- Phase 2 must rerun `analytic_bound.py` if the W2 adaptor encodes the 997 B differently (another WIT length) or if `bench_app_tick()` is not called where `MyDemoTask()` was.
- Done in phase 2: `bench_app_tick()` is where `MyDemoTask()` was. The W2 adaptor sends the 997 B as one BER OctetString (the bench payload is not BER), so 1001 B of BER, WIT 1014 / 1015 B, last segments 24 / 25 B instead of 20 / 21: workload `W2B` of the script, used for every W2 run of the bench (E2, E3d, T0W2). W1 is unchanged (BER Null / BER Integer, as in the demo).

| W2B (ms) | nominal | k=0 | k=1 M1 / M2 | k=2 | k=3 |
|---|---|---|---|---|---|
| N=2, no probes (`584d904`) | 4384.0 | 4404 | 5092 / 5564 | 5920 / 6864 | 7028 / 8444 |
| N=2, probes (pilot E2, E3d) | 4614.7 | 4636 | 5360 / 5857 | 6232 / 7226 | 7398 / 8889 |
| N=1, probes | 2317.9 | 2329 | 2691 / 2939 | 3127 / 3624 | 3710 / 4455 |
| N=3, probes | 6921.1 | 6953 | 8039 / 8785 | 9347 / 10837 | 11096 / 13332 |
