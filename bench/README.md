# Bench: common framework for comparing I2C stacks

Phase 1 of the comparison plan (`feature/bench-common`). This branch holds only
what is shared by every stack: firmware in `bench/common/`, host tests in
`test/bench/`, scripts in `tools/bench/`. Nothing in `PARSECS/` changes. The
adapters (`bench/<stack>/`) and the firmware projects come in phases 2-7.

## Firmware (`bench/common/`)

| File | Role |
|---|---|
| `bench_probe.h/.c` | GPIO probes through `BSRR`; empty macros without `-DBENCH` |
| `bench_time.h/.c` | DWT `CYCCNT` (168 MHz, ~6 ns), 64-bit extension, sample buffer |
| `bench_app.h/.c` | W1/W2 application (master and slave), run state machine, log lines |
| `bench_transport.h` | abstract transport each stack implements (`bench/<stack>/transport.c`) |
| `bench_fault.h/.c` | Bernoulli / periodic byte inversion, direction, bus holds, NRST of mobility |
| `bench_load.h/.c` | two CPU load tasks for E6 (period 5 ms, busy time from `CYCCNT`) |
| `bench_cmd.h/.c` | USB CDC command parser (`RUN`, `STOP`, `STATUS`, `CONFIG?`, `EVREMOTE`) |
| `bench_log.h/.c` | numbered bench log lines over `LOG_SERIAL` (`PARSECS/log.c`, unchanged) |
| `i2c_bytepipe.h/.c` | byte channel for MIN, tinyproto and the libcsp polling mode (no HAL) |
| `i2c_bytepipe_stm32.c` | HAL glue of the byte channel (defines the HAL I2C callbacks) |
| `bench_config.h` | pins, sizes, timeouts, build identification |

### Integration in a firmware project (phases 2-7)

1. Add `bench/common/*.c` to the sources (`i2c_bytepipe*.c` only for the
   byte-channel stacks; never together with `PARSECS_Layer1.c`, both define
   the HAL I2C callbacks) and `bench/common` to the include path. Projects
   without `PARSECS/` still compile `../PARSECS/log.c` for `LOG_SERIAL`.
2. Compile with `-DBENCH -DBENCH_STACK=\"<stack>\" -DBENCH_CONFIG=\"C0\"
   -DBENCH_GIT_HASH=\"<git rev-parse --short HEAD>\" -DBENCH_CFLAGS=\"<flags>\"`
   (CMake: `execute_process(git rev-parse ...)`).
3. `usbd_cdc_if.c`, in `CDC_Receive_FS` (USER CODE section): `bench_cmd_rx(Buf, *Len);`
   before `USBD_CDC_ReceivePacket`.
4. After the stack is initialised: `bench_app_init(BENCH_ROLE_MASTER, 0)` or
   `bench_app_init(BENCH_ROLE_SLAVE, <0 comm | 1 mobility | 2 pm>)`, then
   `bench_app_register_task(name, handle)` for every task whose stack is reported.
5. `bench_app_tick()` once per loop of the application task (every 1 ms tick);
   for PARSECS it replaces `MyDemoTask()` in `myTestTask`.
6. `vApplicationIdleHook` (with `configUSE_IDLE_HOOK 1`): `bench_app_idle_hook();`
7. The I2C driver of the stack calls `bench_fault_tx_byte(b)` for every
   protocol byte right before it goes on the wire (not for fill bytes such
   as the PARSECS dummy `0x00`). Probes, the same definition for every stack:
   PE8 around the communication job (L1 / driver / router / byte-channel round),
   PE9 at the top and bottom of the `I2C1_EV/ER` and `DMA1_Stream0/6` IRQ handlers
   in `stm32f4xx_it.c` (USER CODE sections; not in the HAL callbacks, so the ISR
   time includes HAL), PE10 around the stack's upper layers (protocol job,
   segmentation, encoding) when the stack has a separate job for them, and never
   around `bench_app_tick()`, which raises PE15 itself (master).
8. Task priorities follow plan section 3.1 (I2C task = `PARSECS_LowLevelTask`,
   protocol task = `PARSECS_Protocol_Interface_Task`, test app = `DemoTask`).

### Pins

| Pin | Master | Slaves (comm, mobility) |
|---|---|---|
| PE7 | high from t_send to t_recv (RTT) | - |
| PE8 | communication task (L1 / driver / router) | same role |
| PE9 | I2C1 EV/ER + DMA1 Stream0/6 IRQ handlers | same role |
| PE10 | upper layers of the stack (protocol job) | same role |
| PE11, PE12 | load tasks 1 and 2 (E6) | - |
| PE13 | **open drain, wired to NRST of mobility** (E5) | - |
| PE14 | **run marker**: high from RUN_START to RUN_END | - |
| PE15 | test application, `bench_app_tick()` (set by bench_app itself) | - |
| PB6 / PB7 | SCL / SDA (I2C1, 400 kHz, external 5 V pull-ups) | same |

PE8-PE15 are free in both `.ioc` files; `bench_probe_init()` configures them, so
the `.ioc` does not need to change. PE13 is open drain and idles released:
NRST of mobility keeps its own pull-up and the reset button keeps working.

### Wiring

- PE13 of the master -> NRST of the mobility board (pin header next to the
  reset button, `NRST` on P1), plus the common GND already there.
- Saleae Logic Pro 16 (15 of 16 inputs, plan 3.3.2; numbering in
  `tools/bench/station.example.yaml`): SCL, SDA, master PE7, PE8, PE9, PE10,
  PE11, PE12, PE14, PE15; comm PE8, PE9, PE10; mobility PE8, PE9, PE10. Digital
  >= 25 MS/s, threshold 3.3 V, the same for every run.
- **USB, no hub:** during the runs each board has only its application CDC
  port (CN5, micro-USB) on the PC, plus the Saleae (directly on a USB 3
  port): 4 ports, 5 with pm (E7 only). ST-LINK (CN1, mini-USB) is plugged in
  by hand only to flash. CN5 does not power the board, so the boards take
  5 V from the external supply. Keep every board on the same USB port of the
  PC (on macOS the `/dev/cu.usbmodem*` name follows the physical port).
- **Resets between sessions:** the runner sends the USB `RESET` command
  (`NVIC_SystemReset`): a system reset, not a cold start, recorded in
  `meta.json`. With ST-LINK cables plugged in (`reset: stlink`) or a hub
  supported by `uhubctl` (`reset: uhubctl`) the runner can do those instead.

### Commands (USB CDC, one per line)

```
RUN <exp> <params> <target> <min_s> <max_s>
STOP | STATUS | CONFIG? | EVREMOTE <n> | RESET
```

`RESET` answers `OK reset` and resets the board 50 ms later; during a run it
is refused (`ERR busy`), so `STOP` comes first.

`params` and `target` are comma-separated `key=value` lists (`-` = empty):

| Key | Meaning (default) |
|---|---|
| `w` | workload 1 (W1) or 2 (W2) (1) |
| `slaves` | mask: 1 comm, 2 mobility, 4 pm (3) |
| `pause` | cycle pause in ms (10) |
| `fm`, `p`, `n`, `fdir`, `fseed` | fault mode `none/bern/per`, probability (e.g. `1e-3`), period (97), direction `m/s/both`, seed |
| `hold`, `hold_every` | bus hold in ms, every N-th cycle (E4) |
| `nrst`, `nrst_mean`, `nrst_seed` | mobility reset duration, mean interval (uniform in [mean/2, 3 mean/2]), seed (E5) |
| `load`, `lprio` | CPU load % and FreeRTOS priority of the load tasks (E6) |
| `warm` | warm-up seconds excluded from the statistics and the target (30) |
| `id` | slave only: expected identity (42/43/44), reported as `id_ok` |
| target `n`, `ev` | requests per slave, events (injections + holds + resets) |

The master stops at the first pause in which `n` and `ev` are reached and
`min_s` has passed (`reason=target`), at `max_s` (`reason=cap`) or on `STOP`.
Slave-side injections reach the master target through `EVREMOTE`, sent by
`runner.py` from the slaves' `STAT` lines.

### Log format

Every bench line is `@<line> <TYPE> <fields>`; `<line>` counts bench lines
from boot, so a line lost in the USB log ring is a gap. Times are CYCCNT
cycles (64-bit, 168 MHz). Lines are written in the cycle pause (at most 8 per
tick; the pause lasts until the buffers are empty), never during a request.

| Type | Fields |
|---|---|
| `BOOT` | `role stack cfg git uid self cpu_hz tick_hz cc flags` |
| `RUN_START` | `exp params target min_s max_s p_ppb fseed t` (slave: `id_ok`) |
| `WARMUP_END` | `seq t` (first measured sequence number) |
| `S` | `seq slave work status t_send t_recv` (status 0 PASS, 1 TIMEOUT, 2 CORRUPT, 3 SEND_ERR) |
| `F` | `INJ/HOLD_START/HOLD_END/NRST_ASSERT/NRST_RELEASE t arg` |
| `L` | `slave seq t`: late or duplicate response (seq = 4294967295 for W1) |
| `C` | every 1000 cycles: stack counters + `inj bytes` |
| `STAT` | slave, every second during a run: `inj bytes req reqbad` |
| `RES` | `cpu_permille heap_min total_cyc`, then `task stack_free_words` per task |
| `RUN_END` | `n ev reason=<target\|cap\|stop>` + `n0 n1 n2 pass fail corrupt late drop_s drop_e cycles t` |
| `STATUS`, `OK`, `ERR` | answers to commands |

## Toolchain (the same for every stack, plan 3.1)

Every bench image of every stack is built with **xPack GNU Arm Embedded GCC
13.3.1-1.1** (`arm-none-eabi-gcc 13.3.1 20240614`), CMake >= 4.1 and Ninja,
build type `Debug` (`-Og -g`, the CLion profile of the PARSECS projects) and the
flags of the PARSECS CMake projects (`-mcpu=cortex-m4 -mthumb -mfpu=fpv4-sp-d16
-mfloat-abi=hard -ffunction-sections -fdata-sections`). The version is in the
`cc=` field of every `BOOT` line.

- Download: `https://github.com/xpack-dev-tools/arm-none-eabi-gcc-xpack/releases/tag/v13.3.1-1.1`
  (`...-linux-x64.tar.gz`, `...-darwin-arm64.tar.gz`, `...-win32-x64.zip`), unpack,
  pass its `bin/` with `--toolchain-bin` (or put it first in `PATH`).
- CMake and Ninja: `pip install cmake ninja`, or the ones shipped with CLion.
- The `.elf` files are built once and flashed as they are; the board PC needs
  no toolchain, only ST-LINK for the manual flash.
## PARSECS (phase 2, `feature/bench-parsecs`)

| Where | What |
|---|---|
| `PARSECS/PARSECS_Bench.h`, `PARSECS_Layer1.c` | the only change in `PARSECS/`: the TX byte of Layer 1 (master `start_round`, slave `HAL_I2C_AddrCallback`) goes through `PARSECS_BENCH_TX()`, after the existing `fault_inject()`; without `-DBENCH` the macro is `(b)` |
| `bench/parsecs/transport.c` | `bench_transport` over `PARSECS_Protocol_USER_Send/Receive`: W1 = GetRequest 0x01 / GetResponse (BER Integer), W2 = CallRequest 0xFE / CallResponse with the 997 B as one BER OctetString (WIT frame 1014 B, 5 PDUs); bus holds through `PARSECS_Layer1_HoldLinesLow/ReleaseLines`; `C` line counters `retx`, `ldown` (LINK_DOWN events), `link`, `hp` (A/L/V = ABSENT/LINKING/ACTIVE), `l7err`, `unexp` |
| `bench/parsecs/bench.cmake` | `-DBENCH=ON` adds `bench/common/bench_*.c` + the adapter and the `BENCH_*` defines; off by default |
| `PARSECS_RT_*/Core/Src/freertos.c` | bench loop instead of `MyDemoTask` (PE8 = Low Level job, PE10 = High Level job), idle hook, no heartbeat task, `myTestTask` stack 600 words (generated attribute, inside `#ifdef BENCH`: re-check after a CubeMX regeneration) |
| `stm32f4xx_it.c`, `usbd_cdc_if.c`, `FreeRTOSConfig.h`, `i2c.c` | PE9 around the I2C1 EV/ER and DMA1 Stream0/6 handlers, `bench_cmd_rx`, `configUSE_IDLE_HOOK 1`, `BENCH_I2C_HZ` (E10); all in USER CODE sections under `#ifdef BENCH` |
| `feature/bench-parsecs-nohp` | the same commits on `584d904` (E1-HP, no hot-plug) |
| `test/bench_parsecs/` | end-to-end host test: real PARSECS L2-L7 + bench app + adapter in 3 processes, Layer 1 stand-in, W1/W2/faults/holds (`make -C test/bench_parsecs run`) |

Build (`tools/bench/build_parsecs.py`, writes `build-bench/<config>/<board>.elf` for `campaign/parsecs.yaml`):

```
python3 tools/bench/build_parsecs.py --config C0          # master, comm, mobility, pm
python3 tools/bench/build_parsecs.py --config C0_80k      # E10
python3 tools/bench/build_parsecs.py --config C0_nohp --src <worktree of feature/bench-parsecs-nohp>
python3 tools/bench/build_parsecs.py --config plain --compare <dir with master.elf, comm.elf built from main>
```

By hand: `cmake -DBENCH=ON -DBENCH_CONFIG=C0 [-DBENCH_I2C_HZ=80000]`, slave
images with `-DCMAKE_C_FLAGS=-DPARSECS_SLAVE_INDEX=<0|1|2>`. The stack's own
debug lines (`I2C_PROTOCOL_DEBUG` in `PARSECS_Debug.h`, on in `main`) stay on:
they are part of the measured build.

## Host tests

```
make -C test/bench run      # 14 + 5 test groups: fault, W2, commands, time/log, app, byte pipe
make -C test/bench syntax   # target-only code against the STM32/FreeRTOS headers (no ARM toolchain)
make -C tools/bench test    # host tests + pytest (stats, EVT, parser, capture tools, validation, runner)
make -C tools/bench check-date-noi-7 DATA7="<path>/Capturi Saleale/date_noi_7"
make -C tools/bench check-bound DATA7="<path>/date_noi_7" DATA8="<path>/date_noi_8"
```

## Tools (`tools/bench/`)

| Script | Use |
|---|---|
| `run_order.py` | campaign files -> run list (sessions shuffled across stacks, runs inside a session shuffled, fixed seed) |
| `runner.py` | runs the list: flash, reset, commands, Saleae, logs, `meta.json`, validation, retries; `--dry-run` |
| `validate_run.py` | plan 5.3 checks of one run directory -> `validation.json` |
| `parse_log.py` | bench log parser (also the legacy `rtt=<ms>` demo logs) |
| `dwt_stats.py` | R statistics (4.1), delivery ratio with Wilson interval, goodput |
| `probe_stats.py` | WCET/AET/MET, period jitter, U = ET/T per probe channel |
| `wire_stats.py` | transactions, gaps, bytes on the wire, occupancy, excess duration (stretching), SCL low times |
| `crossval.py` | DWT RTT vs PE7 pulse (< 1 us); legacy mode for `date_noi_*` |
| `stats.py` | ECDF, block bootstrap, Brown-Forsythe, Mann-Whitney + Cliff's delta, Wilson, Holm, ACF, Welch, windows |
| `evt.py` | block maxima, Gumbel/GEV, independence/identical-distribution tests, pWCET |
| `figures.py` | ECDF/CCDF, R per transaction, task timing |
| `analytic_bound.py` | PARSECS latency bound R_k and time to LINK_DOWN from the code constants (`bench/ANALYTIC_BOUND.md`); checks PE7 pulses, logs and the I2C table against it |

Setup on the bench PC: `pip install -r tools/bench/requirements.txt`, Logic 2
with *Preferences > Automation > Enable automation server*,
`cp tools/bench/station.example.yaml tools/bench/station.yaml` and fill in the
ports (`ls /dev/cu.usbmodem*`) and the channel numbering (`flash: manual`,
`reset: command` by default; OpenOCD and the ST-LINK serials only for
`flash: openocd`).

Manual flash: when a session needs other firmware, the runner prints which
`.elf` goes on which board and waits for Enter. After the flash it resets the
boards with `RESET` and checks every `BOOT` line (stack, configuration, git,
board index); a board with the wrong firmware is named and the runner asks
again. `run_order.py` keeps the sessions with the same firmware together, so
each firmware is flashed once (`--no-group` for the fully random order).
A session can name its physical setup (`setup:` in the campaign file, e.g. which
slaves are on the bus); the runner asks for it whenever it changes, and
`run_order.py` keeps the sessions with the same setup together inside a
firmware group.
Then:

```
cd tools/bench
python3 run_order.py campaign/<stack>.yaml --campaign pilot -o plan.yaml
python3 runner.py plan.yaml --station station.yaml --dry-run
python3 runner.py plan.yaml --station station.yaml --out "../../../Capturi Saleale/bench"
```

### Capture folders

```
Capturi Saleale/bench/<pilot|final>/<stack>/<exp>_<config>_s<session>/
    master.log comm.log mobility.log [pm.log]   raw USB logs of the run
    meta.json                                    request, firmware hashes, BOOT headers, reset kind
    validation.json                              plan 5.3 checks
    capture/digital.csv                          probe channels (SCL/SDA only in capture.sal)
    capture/i2c.csv                              I2C analyser table
    capture/capture.sal
Capturi Saleale/bench/<campaign>/<stack>/session_<name>/   logs between runs
Capturi Saleale/bench/<campaign>/failed/<stack>/<run>_a<attempt>/
Capturi Saleale/bench/<campaign>/report_<date>.json
```

A 20-minute capture at 25 MS/s is large; `export_i2c: false` in the station
file skips the I2C table (it can be exported later from `capture.sal`).
