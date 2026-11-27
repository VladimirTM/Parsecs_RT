#ifndef BENCH_TIME_H
#define BENCH_TIME_H

/* DWT CYCCNT timestamps (168 MHz, ~6 ns) and the sample buffer (plan 3.3.1).
 * CYCCNT wraps every 25.6 s; bench_time_now64() extends it and must run at
 * least once per wrap (bench_app_tick calls it every tick). */

#include <stdbool.h>
#include <stdint.h>
#include "bench_port.h"

typedef struct
{
	uint32_t seq;
	uint32_t t_send;   /* CYCCNT just before bench_transport_send */
	uint32_t t_recv;   /* CYCCNT just after the complete response */
	uint8_t slave;     /* 0 comm, 1 mobility, 2 pm */
	uint8_t work;      /* BENCH_W1 / BENCH_W2 */
	uint8_t status;    /* bench_status_t */
} bench_sample_t;

void bench_time_init(void);

static inline uint32_t bench_cyc(void)
{
	return BENCH_CYCCNT();
}

uint64_t bench_time_now64(void);
/* 64-bit time of a CYCCNT value taken less than 2^32 cycles (25.6 s) ago. */
uint64_t bench_time_extend(uint32_t c);

bool bench_time_push(const bench_sample_t *s);
/* Writes up to max_lines "@n S" lines; returns how many were written. */
uint32_t bench_time_flush(uint32_t max_lines);
uint32_t bench_time_pending(void);
uint32_t bench_time_dropped(void);
void bench_time_reset_buffer(void);

#endif
