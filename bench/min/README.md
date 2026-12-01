# Bench: MIN (plan phase 4)

MIN (`third_party/min`, github.com/min-protocol/min @ `40315e7`, MIT) over
the common byte channel `i2c_bytepipe`, with the common application
`bench_app`. **MIN's source is not modified and there is no patch**
(`patches/` does not exist): everything below is glue, configuration or the
way `min.c` is compiled.

## Layout

| Path | Role |
|---|---|
| `transport.c` | `bench_transport_*`: segmentation and reassembly, MIN application handler, polling of the slaves, counters |
| `i2c/min_chan.c` | MIN callbacks `min_tx_byte/space/start/finished` over `i2c_bytepipe` (no HAL); counts retransmissions |
| `i2c/min_i2c_stm32.c` | target: HAL ops of the byte channel (`bp_stm32_ops` from `bench/common`), I2C re-init after a bus hold |
| `port/min_port.c` | `min_time_ms` (FreeRTOS tick), MIN diagnostic hook (CRC / EOF / length drops) |
| `min_inst.c`, `min_inst_rename.h` | one `min.c` instance per port (see below) |
| `config/C0.h C1.h C1K1.h` | configurations (plan 3.4) |
| `../../tools/bench/build_min.py` | builds master/comm/mobility/pm of one configuration into `build-bench/min/<cfg>/<board>.elf` + `manifest.json` (pinned gcc 13.3.1, as `build_parsecs.py`) |
| `../../BENCH_MIN_master`, `../../BENCH_MIN_slave` | firmware projects |
| `../../test/bench_min` | host tests (`make run`, `make syntax`) |
| `../../tools/bench/campaign/min.yaml` | final-campaign entries; `campaign/verify/min_t0.yaml`, `min_check.yaml`: on-board check of this phase |

## Configurations

| | C0 (authors) | C1 (PARSECS budgets) | C1K1 (E8a) |
|---|---|---|---|
| `MAX_PAYLOAD` | 255 | 250 | 250 |
| frame retransmission | 50 ms | 140 ms (70 rounds x 2 ms) | 140 ms |
| periodic ACK | 25 ms | 70 ms (authors' ratio 1/2) | 70 ms |
| `TRANSPORT_IDLE_TIMEOUT_MS` | 1000 | 1500 (~ PARSECS LINK_DOWN) | 1500 |
| window / FIFO | 16 / 16 frames, 1024 B | same | same |
| byte channel K (B/round/direction) | 32 | 32 | **1** (bus schedule of PARSECS) |

No C2: the plan keeps the window-1 ablation for libcsp and tinyproto. For
MIN it would be one line (`TRANSPORT_MAX_WINDOW_SIZE 1`) if the team wants it.
E8a uses C1, not C0: at 1 B/round a W1 exchange takes ~70 ms, longer than
the C0 frame timeout, which would mix spurious retransmissions into the ablation.

## Decisions in the glue (to report in the article)

1. **Segmentation like PARSECS** (plan 3.2). Message = length (2 B) +
   reserved (1 B) + data, cut into MIN frames of <= 250 B, each starting with
   `msg_no` and `index | 0x80` on the last one. W2 (997 B) = 4 x 250 + 10 B
   of MIN payload, the split of the 5 PARSECS WIT PDUs; W1 = one 6-byte frame.
   A message goes to MIN only if all its segments fit in the FIFO; otherwise
   `send` answers busy and `bench_app` retries next tick (counted in R).
2. **One `min.c` per port.** In `min.c` @ `40315e7` the payload ring of the
   transport FIFO (`payloads_ring_buffer`) is a single global array, while
   every `min_context` keeps its own offsets into it. With two contexts on the
   master, the payloads of comm and mobility overwrite each other, and the
   CRC is computed at send time over the overwritten bytes, so the receiver
   accepts them (`test_shared_payload_ring_defect`: port 0 queues `'A' x 100`,
   the receiver accepts `'B' x 100`). `min.c` is therefore compiled once per
   port with its public functions and that array renamed
   (`-DMIN_INST=p<i>_ -include min_inst_rename.h`): same source, separate memory.
   This is a defect of MIN with several contexts; worth one sentence in the paper.
3. **RESET at boot.** Every node calls `min_transport_reset(ctx, true)` (MIN's
   API for "I have gone away") after init. Without it a rebooted slave (E5)
   never resynchronises: it expects SEQ 0, the master keeps sending SEQ n,
   every frame is dropped as a sequence mismatch and every ACK is spurious
   (`test_node_reset_without_boot_reset`: 0/100 after the reset; with it 100/100).
4. **Settle rounds.** When a slave enters the polling, the first
   `BMIN_SETTLE_ROUNDS` rounds (2 at K = 32, 17 at K = 1) carry no new
   request (`send` = busy). Otherwise the first request crosses the slave's
   boot RESET in the same round: the slave accepts it, the master then empties
   its FIFO on the RESET, the SEQ counters disagree, and a later request is
   acknowledged by MIN without being delivered. Only the first request of a
   session is delayed (warm-up; a few ms in T0).
5. **Which slaves are polled.** A slave is polled from the first request the
   application sends it, and no longer after 5 s without requests, without
   bytes from it and with nothing in its FIFO. So E1 polls comm + mobility
   (one round each per 2 ms), E7a only comm (every tick), like the
   auto-scaling of PARSECS; pm costs nothing when it is not used.
6. **No reaction to the application timeout** (`bench_transport_abort` is
   empty): MIN has no notion of giving up, so it keeps retransmitting and a
   late answer appears as an `L` line. The slave keeps one reply pending if
   MIN's FIFO is full (bench_app does not retry replies).
7. **Counters.** MIN does not count retransmissions or CRC drops.
   Retransmissions are counted from the TX byte stream (SEQ of a data frame
   already sent); CRC / EOF / length drops through `min_debug_print`, which
   MIN calls when built with `MIN_DEBUG_PRINTING` (the authors' option, same
   behaviour; the hook compares the first character of a constant string).
8. **Task, priorities, probes** (plan 3.1, `bench/README.md` "Pins"): everything
   runs in `myTestTask` (`osPriorityLow`, 1 ms loop), like PARSECS.
   **PE8** = `bmin_protocol_tick` (min_poll per port: MIN framing, CRC, ARQ) +
   `bmin_link_tick` (one byte-channel round), the counterpart of
   `PARSECS_LowLevelTask` (L1-L3); **PE9** = I2C1 EV/ER and DMA1 Stream0/6 IRQ
   handlers (`stm32f4xx_it.c`, as PARSECS); **PE15** = `bench_app_tick`
   (raised by bench_app itself, master). **PE10 stays low**: MIN has no layer
   above its framing/ARQ like PARSECS L4-L7; our segmentation runs inside
   `min_poll` (reassembly) and inside the application's `send`/`poll` calls.
   MIN creates no task.

## Differences from PARSECS_RT_master/slave

`Drivers/` and `Middlewares/` are used from `PARSECS_RT_master` (same files).
`Core/` and `USB_DEVICE/` are copies; changed: `main.c` (PARSECS init removed,
7 lines), `freertos.c` (bench loop, idle hook, no heartbeat task, myTestTask
stack 300 -> 600 words, all as in the PARSECS bench build of
`feature/bench-parsecs`; 58 lines), `FreeRTOSConfig.h` (`configUSE_IDLE_HOOK 1`),
`usbd_cdc_if.c` (`bench_cmd_rx`, 2 lines), `stm32f4xx_it.c` (PE9 in the
I2C1/DMA IRQ handlers, the same change as the PARSECS bench build); slave `Application/slave_identity.h`
replaced (own address from `BENCH_SLAVE_INDEX`). `PARSECS/log.c` is compiled unchanged for `LOG_SERIAL`.
Build type `Debug` (`-Og -g`) and the pinned toolchain, as the PARSECS images
(bench/README.md, "Toolchain"); the compiler is printed in the `BOOT` line
(`cc=`) and in `manifest.json`.

## What MIN guarantees (from the code, for the related-work table)

- Retransmission: the least recently sent unacknowledged frame, every
  `TRANSPORT_FRAME_RETRANSMIT_TIMEOUT_MS`, **with no limit on the number**, but
  only while something was received from the peer in the last
  `TRANSPORT_IDLE_TIMEOUT_MS`. No failure is ever reported to the application.
- Bounded recovery: **none**. Host tests (K = 32): a frame that cannot get
  through is retransmitted 5995 times in 60 s and 11995 in 120 s (C0; C1
  2140 / 4285) while the peer keeps talking; with a silent peer MIN stops
  after ~1 s (19 retransmissions in C0) and keeps the frame forever; if the
  bytes were lost meanwhile, it moves again only when new traffic is queued.
- Integrity: CRC32 per frame; no silent corruption in any host run (byte
  inversion p = 1e-3 and 1e-2, W1 and W2).
- Nominal W2 in C0 already retransmits (58 per 30 requests in the host model):
  a 261-byte frame needs more than 50 ms through the byte channel. C1: 0.

## Host tests

```
make -C test/bench_min run      # C0, C1, C1K1: 94 checks each
make -C test/bench_min syntax   # bench/min + the BENCH_MIN projects against the STM32/FreeRTOS headers
```

One master and two slave nodes, each with the real `transport.c`,
`min_chan.c`, `min_port.c` and its own `min.c` instances, linked over a
simulated byte channel (K bytes per round, round-robin over the polled
slaves) with byte inversion, failed rounds, lost bytes and selective corruption.

## Images (static size, E9)

Built with `tools/bench/build_min.py` (xPack arm-none-eabi-gcc 13.3.1, Debug,
0 warnings), bytes:

| | text | data | bss | RAM (data + bss) |
|---|---|---|---|---|
| master C0 | 88088 | 2004 | 67352 | 69356 |
| slave C0 (comm/mobility/pm) | 83840 | 2004 | 57984 | 59988 |
| master C1 / C1K1 | 88208 | 2004 | 67344 | 69348 |
| slave C1 / C1K1 | 83896-83904 | 2004 | 57976 | 59980 |

The master links three `min.c` instances (`p0_`/`p1_`/`p2_payloads_ring_buffer`,
1024 B each), a slave one. `min.c` needs both `-include` options as `SHELL:`
items in CMake, otherwise CMake drops the second `-include` as a duplicate.

## Lines of code

| | files | lines | code (no blank/comment) |
|---|---|---|---|
| MIN (`min.c` + `min.h`) | 2 | 880 | 595 |
| our firmware glue (`bench/min/**/*.c,h`) | 10 | 745 | 541 |
| our project changes (per project, vs PARSECS) | 5 changed + `slave_identity.h` | 104 changed + 19 | |
| build files (2 CMakeLists, `build_min.py`, test Makefile) | 4 | 434 | 342 |
| host tests (`test/bench_min`) | 4 | 844 | 730 |

`transport.c` (378 lines) is most of the glue; about half of it is the
segmentation that MIN lacks (plan 3.2).

## On the boards (phase 4: T0 + short check)

```
git submodule update --init third_party/min
python3 tools/bench/build_min.py --config C0   # xPack arm-none-eabi-gcc 13.3.1, cmake >= 4.1, ninja (bench/README.md, "Toolchain")
cd tools/bench
python3 run_order.py campaign/verify/min_t0.yaml    --campaign check -o plan_min_t0.yaml
python3 runner.py plan_min_t0.yaml    --station station.yaml --out "../../../Capturi Saleale/bench"
python3 run_order.py campaign/verify/min_check.yaml --campaign check -o plan_min_check.yaml
python3 runner.py plan_min_check.yaml --station station.yaml --out "../../../Capturi Saleale/bench"
```

Expected in the logs: `BOOT ... stack=min cfg=C0 ...` on all three boards
(`self=0` comm, `self=1` mobility); in T0 `RUN_END` with `fail=0 corrupt=0
late=0` and the `C` lines (cycle 0, then every 1000 cycles) with `retx=0 drop=0
crc=0 seqdrop=0 spack=0 segerr=0 txovf=0`; in the E3 check `crc>0` and
`retx>0` in the `C` lines but `corrupt=0` in `RUN_END`.
