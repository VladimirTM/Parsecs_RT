#ifndef BENCH_LOAD_H
#define BENCH_LOAD_H

/* CPU load for E6: two periodic tasks (period BENCH_LOAD_PERIOD_MS), each busy
 * for pct/2 % of the period, timed with CYCCNT, so no calibration loop is
 * needed. Their execution is visible on PE11/PE12. Priority is set per run
 * (CMSIS osPriority value; above the communication task for E6). */

#include <stdint.h>

void bench_load_init(void);   /* creates the tasks, suspended */
void bench_load_set(uint8_t pct, int32_t prio);
uint8_t bench_load_get(void);
/* Busy cycles per task per period for a total load pct (host-tested). */
uint32_t bench_load_busy_cycles(uint8_t pct, uint32_t cpu_hz, uint32_t period_ms);

#endif
