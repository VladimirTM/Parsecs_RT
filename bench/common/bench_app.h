#ifndef BENCH_APP_H
#define BENCH_APP_H

/* Common test application (plan 3.2), the same for every stack.
 *
 * Master: one cycle = request to every slave in the run mask (comm, mobility,
 * pm, in that order), each waiting for its response or its timeout (W1 2000 ms,
 * W2 15000 ms -> FAIL, never retried), then the pause (10 ms by default), in
 * which samples, fault events and counters are written to the log. Bus holds
 * (E4) start at the beginning of the pause of every hold_every-th cycle.
 *
 * W1: request {0x01}, response {identity} (42 comm, 43 mobility, 44 pm).
 * W2: request = 997 B = seq (4 B, little endian) + xorshift32 stream seeded
 *     from seq; the slave echoes it; the master regenerates and compares, so
 *     an old, duplicated or corrupted response is detected.
 *
 * Integration (phase 2 and phases 3-7): bench_app_init() after the stack is
 * up; bench_app_tick() once per loop of the application task (every 1 ms
 * tick); bench_cmd_rx() from CDC_Receive_FS; bench_app_idle_hook() from
 * vApplicationIdleHook (configUSE_IDLE_HOOK 1) for the CPU load figure. */

#include <stdbool.h>
#include <stdint.h>

#include "bench_cmd.h"
#include "bench_transport.h"

typedef enum
{
	BENCH_ST_PASS = 0,
	BENCH_ST_TIMEOUT = 1,
	BENCH_ST_CORRUPT = 2,
	BENCH_ST_SEND_ERR = 3,
} bench_status_t;

typedef enum
{
	BENCH_W2_OK = 0,
	BENCH_W2_STALE = 1,     /* intact payload of an earlier sequence number */
	BENCH_W2_CORRUPT = 2,
} bench_w2_result_t;

extern const uint8_t bench_slave_addr[3];
extern const uint8_t bench_slave_identity[3];

void bench_app_init(bench_role_t role, uint8_t self_index);
void bench_app_tick(void);
void bench_app_idle_hook(void);
/* Tasks whose stack high-water mark is reported in the RES line (max 8). */
void bench_app_register_task(const char *name, void *handle);
void bench_app_boot_header(void);
void bench_app_command(const bench_cmd_t *cmd);
bool bench_app_running(void);

/* W2 payload (host-tested). */
void bench_w2_fill(uint32_t seq, uint8_t *buf, uint16_t len);
bench_w2_result_t bench_w2_check(uint32_t expected_seq, const uint8_t *buf, uint16_t len, uint32_t *got_seq);

#endif
