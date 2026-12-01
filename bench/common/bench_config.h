#ifndef BENCH_CONFIG_H
#define BENCH_CONFIG_H

/* Pins on GPIOE (free in the .ioc of both projects, see bench/README.md). */
#define BENCH_PIN_RTT    7U   /* master: high from t_send to t_recv */
#define BENCH_PIN_COMM   8U   /* communication task (L1 / driver / router) */
#define BENCH_PIN_ISR    9U   /* I2C1 EV/ER and DMA1 Stream0/6 IRQ handlers (stm32f4xx_it.c), every stack */
#define BENCH_PIN_APP   10U   /* upper layers of the stack (protocol job), never the bench application */
#define BENCH_PIN_LOAD1 11U   /* load task 1 (master) */
#define BENCH_PIN_LOAD2 12U   /* load task 2 (master) */
#define BENCH_PIN_NRST  13U   /* master only: open drain, wired to NRST of mobility */
#define BENCH_PIN_RUN   14U   /* master only: high for the whole run (RUN_START..RUN_END) */
#define BENCH_PIN_TEST  15U   /* master only: test application, bench_app_tick() (same for every stack) */

/* Boards: index 0 = comm, 1 = mobility, 2 = pm. */
#define BENCH_MAX_SLAVES      3U
#define BENCH_MASTER_ADDR     0x10U

/* Workloads (plan section 3.2). */
#define BENCH_W1              1U
#define BENCH_W2              2U
#define BENCH_W1_REQUEST      0x01U
#define BENCH_W2_LEN          997U
#define BENCH_W1_TIMEOUT_MS   2000U
#define BENCH_W2_TIMEOUT_MS   15000U
#define BENCH_PAUSE_MS        10U
#define BENCH_RESP_MAX        1024U

/* Sample and event buffers, drained in the cycle pause. */
#define BENCH_SAMPLE_BUF      64U
#define BENCH_EVENT_BUF       128U
#define BENCH_FLUSH_MAX_LINES 24U    /* per pause; LOG_RING_SIZE is 8192 B */
#define BENCH_COUNTERS_EVERY  1000U  /* cycles between stack counter lines */

/* Load tasks (plan E6): period and default priority. */
#define BENCH_LOAD_PERIOD_MS  5U
#ifndef BENCH_LOAD_PRIO_DEFAULT
#define BENCH_LOAD_PRIO_DEFAULT 24   /* osPriorityNormal: above PARSECS myTestTask (osPriorityLow) */
#endif

/* Build identification (set from CMake in phases 2-7). */
#ifndef BENCH_STACK
#define BENCH_STACK "unknown"
#endif
#ifndef BENCH_CONFIG
#define BENCH_CONFIG "C0"
#endif
#ifndef BENCH_GIT_HASH
#define BENCH_GIT_HASH "unknown"
#endif
#ifndef BENCH_CFLAGS
#define BENCH_CFLAGS "unknown"
#endif

#endif
