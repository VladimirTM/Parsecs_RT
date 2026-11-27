#ifndef BENCH_FAULT_H
#define BENCH_FAULT_H

/* Fault injection, identical for every stack (plan 3.5).
 * - Bernoulli: each protocol byte is inverted (XOR 0xFF) with probability p,
 *   drawn from a seeded xorshift32 LFSR (linear over GF(2)).
 * - Periodic: every N-th protocol byte (N = 97 matches PARSECS_L1_FAULT_INJECT_EVERY).
 * - Direction: master TX, slave TX or both; each board applies only its own.
 * - Bursts: SCL+SDA held low from the master for hold_ms.
 * - Node failure: PE13 (open drain) holds NRST of mobility low for nrst_ms at
 *   pseudo-random times (interval uniform in [mean/2, 3*mean/2] after release).
 * Every injection is recorded with its CYCCNT timestamp and written as an
 * "F" line in the cycle pause. */

#include <stdbool.h>
#include <stdint.h>

typedef enum
{
	BENCH_FAULT_NONE = 0,
	BENCH_FAULT_BERNOULLI = 1,
	BENCH_FAULT_PERIODIC = 2,
} bench_fault_mode_t;

#define BENCH_DIR_MASTER_TX 0x1U
#define BENCH_DIR_SLAVE_TX  0x2U
#define BENCH_DIR_BOTH      0x3U

typedef enum
{
	BENCH_EV_INJ = 1,        /* arg = byte index (protocol bytes sent since RUN) */
	BENCH_EV_HOLD_START = 2, /* arg = hold_ms */
	BENCH_EV_HOLD_END = 3,
	BENCH_EV_NRST_ASSERT = 4, /* arg = nrst_ms */
	BENCH_EV_NRST_RELEASE = 5,
} bench_event_t;

typedef struct
{
	uint8_t mode;          /* bench_fault_mode_t */
	uint32_t p_ppb;        /* Bernoulli probability, parts per 1e9 */
	uint32_t period;       /* periodic: every N-th byte */
	uint8_t dir;           /* BENCH_DIR_* */
	uint32_t seed;         /* LFSR seed (0 is replaced by a fixed constant) */
} bench_fault_cfg_t;

void bench_fault_init(bool is_master);
void bench_fault_config(const bench_fault_cfg_t *cfg);
void bench_fault_disable(void);

/* Called by the I2C driver of each stack for every protocol byte just before
 * it goes on the wire (not for fill bytes). Returns the byte to send.
 * Safe in ISR context. */
uint8_t bench_fault_tx_byte(uint8_t b);

/* Raw generator, exposed for the host tests. */
uint32_t bench_lfsr_next(uint32_t *state);
/* Bernoulli threshold for p in parts per 1e9 (exposed for the tests). */
uint32_t bench_fault_threshold(uint32_t p_ppb);

uint32_t bench_fault_injected(void);   /* injections since bench_fault_config */
uint32_t bench_fault_bytes(void);      /* protocol bytes seen since bench_fault_config */

/* Event ring (single producer per context, drained by the app task). */
void bench_fault_record(uint8_t type, uint32_t arg);
uint32_t bench_fault_flush(uint32_t max_lines);
uint32_t bench_fault_events_dropped(void);
void bench_fault_events_reset(void);
uint32_t bench_fault_event_count(uint8_t type);

/* Bursts (master only). Pins go back to I2C and bench_transport_bus_reinit()
 * is called by bench_fault_tick when the hold ends. */
void bench_fault_hold_start(uint32_t hold_ms, uint32_t now_ms);
bool bench_fault_hold_active(void);

/* Node failure (master only). mean_ms = 0 disables it. */
void bench_fault_nrst_config(uint32_t nrst_ms, uint32_t mean_ms, uint32_t seed, uint32_t now_ms);
void bench_fault_nrst_release(void);
bool bench_fault_nrst_active(void);

/* Called every tick by bench_app (hold end, NRST schedule). */
void bench_fault_tick(uint32_t now_ms);

/* Target hooks for the hold (no-ops on the host). */
void bench_fault_port_bus_low(void);
void bench_fault_port_bus_release(void);
void bench_fault_port_nrst(bool assert_low);

/* Decimal/scientific text ("1e-3", "0.01", "5") to parts per 1e9.
 * Returns false on bad syntax or a value above 1. */
bool bench_parse_ppb(const char *s, uint32_t *out);

#endif
