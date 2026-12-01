#include "bench_fault.h"
#include "bench_transport.h"
#include "bench_config.h"
#include "bench_log.h"
#include "bench_port.h"
#include "bench_time.h"

#include <stddef.h>

typedef struct
{
	uint32_t t;
	uint32_t arg;
	uint8_t type;
} ev_t;

static bool master_role;
static volatile uint8_t mode;
static uint8_t dir;
static uint32_t thr, period, lfsr;
static volatile uint32_t bytes, injected;

static ev_t evs[BENCH_EVENT_BUF];
static volatile uint32_t ev_head, ev_tail, ev_dropped;
static uint32_t ev_count[8];

static bool hold_on;
static uint32_t hold_end_ms;

static uint32_t nrst_ms_cfg, nrst_mean, nrst_lfsr, nrst_next_ms, nrst_end_ms;
static bool nrst_on, nrst_enabled;

uint32_t bench_lfsr_next(uint32_t *state)
{
	uint32_t x = *state;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	*state = x;
	return x;
}

uint32_t bench_fault_threshold(uint32_t p_ppb)
{
	if (p_ppb >= 1000000000UL)
	{
		return 0xFFFFFFFFUL;
	}
	return (uint32_t)(((uint64_t)p_ppb << 32) / 1000000000ULL);
}

void bench_fault_init(bool is_master)
{
	master_role = is_master;
	bench_fault_disable();
	bench_fault_events_reset();
	hold_on = false;
	nrst_on = false;
	nrst_enabled = false;
}

void bench_fault_config(const bench_fault_cfg_t *cfg)
{
	uint32_t key = bench_irq_lock();
	mode = BENCH_FAULT_NONE;
	dir = cfg->dir;
	thr = bench_fault_threshold(cfg->p_ppb);
	period = cfg->period;
	lfsr = (cfg->seed != 0U) ? cfg->seed : 0x9E3779B9UL;
	bytes = 0U;
	injected = 0U;
	if (cfg->mode == BENCH_FAULT_BERNOULLI || (cfg->mode == BENCH_FAULT_PERIODIC && cfg->period != 0U))
	{
		mode = cfg->mode;
	}
	bench_irq_unlock(key);
}

void bench_fault_disable(void)
{
	mode = BENCH_FAULT_NONE;
}

uint8_t bench_fault_tx_byte(uint8_t b)
{
	uint8_t m = mode;
	if (m == BENCH_FAULT_NONE)
	{
		return b;
	}
	uint8_t mine = master_role ? BENCH_DIR_MASTER_TX : BENCH_DIR_SLAVE_TX;
	if ((dir & mine) == 0U)
	{
		return b;
	}
	uint32_t key = bench_irq_lock();
	uint32_t idx = bytes++;
	bool hit;
	if (m == BENCH_FAULT_BERNOULLI)
	{
		hit = bench_lfsr_next(&lfsr) < thr;
	}
	else
	{
		hit = ((idx + 1U) % period) == 0U;
	}
	if (hit)
	{
		injected++;
		b ^= 0xFFU;
	}
	bench_irq_unlock(key);
	if (hit)
	{
		bench_fault_record(BENCH_EV_INJ, idx);
	}
	return b;
}

uint32_t bench_fault_injected(void)
{
	return injected;
}

uint32_t bench_fault_bytes(void)
{
	return bytes;
}

void bench_fault_record(uint8_t type, uint32_t arg)
{
	uint32_t key = bench_irq_lock();
	if (type < 8U)
	{
		ev_count[type]++;
	}
	if (ev_head - ev_tail >= BENCH_EVENT_BUF)
	{
		ev_dropped++;
	}
	else
	{
		ev_t *e = &evs[ev_head % BENCH_EVENT_BUF];
		e->t = bench_cyc();
		e->arg = arg;
		e->type = type;
		ev_head++;
	}
	bench_irq_unlock(key);
}

uint32_t bench_fault_flush(uint32_t max_lines)
{
	static const char *const names[] = {"?", "INJ", "HOLD_START", "HOLD_END", "NRST_ASSERT", "NRST_RELEASE"};
	uint32_t n = 0U;
	char a[21];
	while (ev_tail != ev_head && n < max_lines)
	{
		ev_t e = evs[ev_tail % BENCH_EVENT_BUF];
		ev_tail++;
		const char *name = (e.type < 6U) ? names[e.type] : "?";
		bench_logf("F %s %s %lu\n", name, bench_u64(a, bench_time_extend(e.t)), (unsigned long)e.arg);
		n++;
	}
	return n;
}

uint32_t bench_fault_events_dropped(void)
{
	return ev_dropped;
}

uint32_t bench_fault_event_count(uint8_t type)
{
	return (type < 8U) ? ev_count[type] : 0U;
}

void bench_fault_events_reset(void)
{
	uint32_t key = bench_irq_lock();
	ev_head = ev_tail = ev_dropped = 0U;
	for (size_t i = 0; i < 8U; i++)
	{
		ev_count[i] = 0U;
	}
	bench_irq_unlock(key);
}

void bench_fault_hold_start(uint32_t hold_ms, uint32_t now_ms)
{
	if (!master_role || hold_on || hold_ms == 0U)
	{
		return;
	}
	hold_on = true;
	hold_end_ms = now_ms + hold_ms;
	bench_fault_record(BENCH_EV_HOLD_START, hold_ms);
	bench_fault_port_bus_low();
}

bool bench_fault_hold_active(void)
{
	return hold_on;
}

static uint32_t nrst_interval(void)
{
	/* uniform in [mean/2, 3*mean/2] */
	uint32_t r = bench_lfsr_next(&nrst_lfsr);
	return nrst_mean / 2U + (uint32_t)(((uint64_t)r * nrst_mean) >> 32);
}

void bench_fault_nrst_config(uint32_t nrst_ms, uint32_t mean_ms, uint32_t seed, uint32_t now_ms)
{
	bench_fault_nrst_release();
	nrst_ms_cfg = nrst_ms;
	nrst_mean = mean_ms;
	nrst_lfsr = (seed != 0U) ? seed : 0x2545F491UL;
	nrst_enabled = master_role && (mean_ms != 0U) && (nrst_ms != 0U);
	if (nrst_enabled)
	{
		nrst_next_ms = now_ms + nrst_interval();
	}
}

void bench_fault_nrst_release(void)
{
	if (nrst_on)
	{
		bench_fault_port_nrst(false);
		nrst_on = false;
		bench_fault_record(BENCH_EV_NRST_RELEASE, 0U);
	}
	nrst_enabled = false;
}

bool bench_fault_nrst_active(void)
{
	return nrst_on;
}

void bench_fault_tick(uint32_t now_ms)
{
	if (hold_on && (int32_t)(now_ms - hold_end_ms) >= 0)
	{
		bench_fault_port_bus_release();
		hold_on = false;
		bench_fault_record(BENCH_EV_HOLD_END, 0U);
		bench_transport_bus_reinit();
	}
	if (!nrst_enabled)
	{
		return;
	}
	if (!nrst_on && (int32_t)(now_ms - nrst_next_ms) >= 0)
	{
		nrst_on = true;
		nrst_end_ms = now_ms + nrst_ms_cfg;
		bench_fault_port_nrst(true);
		bench_fault_record(BENCH_EV_NRST_ASSERT, nrst_ms_cfg);
	}
	else if (nrst_on && (int32_t)(now_ms - nrst_end_ms) >= 0)
	{
		bench_fault_port_nrst(false);
		nrst_on = false;
		bench_fault_record(BENCH_EV_NRST_RELEASE, 0U);
		nrst_next_ms = now_ms + nrst_interval();
	}
}

bool bench_parse_ppb(const char *s, uint32_t *out)
{
	/* mantissa digits with optional '.', optional e[+-]exp */
	uint64_t mant = 0U;
	int frac_digits = 0, exp10 = 0, digits = 0;
	bool dot = false;
	if (s == NULL || *s == '\0')
	{
		return false;
	}
	for (; *s != '\0' && *s != 'e' && *s != 'E'; s++)
	{
		if (*s == '.')
		{
			if (dot) return false;
			dot = true;
			continue;
		}
		if (*s < '0' || *s > '9') return false;
		if (mant < 100000000000000ULL)
		{
			mant = mant * 10U + (uint64_t)(*s - '0');
			if (dot) frac_digits++;
		}
		else if (!dot)
		{
			exp10++;
		}
		digits++;
	}
	if (digits == 0) return false;
	if (*s == 'e' || *s == 'E')
	{
		s++;
		int sign = 1, e = 0, ed = 0;
		if (*s == '-') { sign = -1; s++; }
		else if (*s == '+') { s++; }
		for (; *s != '\0'; s++)
		{
			if (*s < '0' || *s > '9' || e > 99) return false;
			e = e * 10 + (*s - '0');
			ed++;
		}
		if (ed == 0) return false;
		exp10 += sign * e;
	}
	/* value = mant * 10^(exp10 - frac_digits); want value * 1e9 */
	int shift = exp10 - frac_digits + 9;
	while (shift > 0)
	{
		if (mant > 1000000000ULL) return false;
		mant *= 10U;
		shift--;
	}
	while (shift < 0)
	{
		mant /= 10U;
		shift++;
	}
	if (mant > 1000000000ULL) return false;
	*out = (uint32_t)mant;
	return true;
}

#ifdef BENCH_HOST
__attribute__((weak)) void bench_fault_port_bus_low(void) {}
__attribute__((weak)) void bench_fault_port_bus_release(void) {}
void bench_fault_port_nrst(bool assert_low) { bench_host_nrst = assert_low; }
#else
#include "stm32f4xx_hal.h"

/* SCL+SDA as open-drain outputs driven low (the demo's DEMO_BUS_HOLD_MS).
 * The two bus hooks are weak: a stack whose driver recovers the bus on its
 * own (and would fight a raw GPIO hold) overrides them in bench/<stack>/ and
 * holds the lines through its driver instead. */
__attribute__((weak)) void bench_fault_port_bus_low(void)
{
	GPIO_InitTypeDef g = {0};
	HAL_GPIO_WritePin(GPIOB, GPIO_PIN_6 | GPIO_PIN_7, GPIO_PIN_RESET);
	g.Pin = GPIO_PIN_6 | GPIO_PIN_7;
	g.Mode = GPIO_MODE_OUTPUT_OD;
	g.Pull = GPIO_NOPULL;
	g.Speed = GPIO_SPEED_FREQ_LOW;
	HAL_GPIO_Init(GPIOB, &g);
}

/* SDA first, then SCL (a STOP-like edge), then back to the I2C alternate
 * function; the stack re-initialises I2C1 in bench_transport_bus_reinit(). */
__attribute__((weak)) void bench_fault_port_bus_release(void)
{
	GPIO_InitTypeDef g = {0};
	HAL_GPIO_WritePin(GPIOB, GPIO_PIN_7, GPIO_PIN_SET);
	for (volatile uint32_t i = 0U; i < 200U; i++) {}
	HAL_GPIO_WritePin(GPIOB, GPIO_PIN_6, GPIO_PIN_SET);
	for (volatile uint32_t i = 0U; i < 200U; i++) {}
	g.Pin = GPIO_PIN_6 | GPIO_PIN_7;
	g.Mode = GPIO_MODE_AF_OD;
	g.Pull = GPIO_NOPULL;
	g.Speed = GPIO_SPEED_FREQ_LOW;
	g.Alternate = GPIO_AF4_I2C1;
	HAL_GPIO_Init(GPIOB, &g);
}

void bench_fault_port_nrst(bool assert_low)
{
	if (assert_low)
	{
		BENCH_GPIO_CLR(BENCH_PIN_NRST);
	}
	else
	{
		BENCH_GPIO_SET(BENCH_PIN_NRST);
	}
}
#endif
