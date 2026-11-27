#include "bench_time.h"
#include "bench_config.h"
#include "bench_log.h"

static uint32_t last_lo;
static uint32_t hi;
static bench_sample_t ring[BENCH_SAMPLE_BUF];
static uint32_t r_head, r_tail, r_dropped;

void bench_time_init(void)
{
#ifndef BENCH_HOST
	CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
	DWT->CYCCNT = 0U;
	DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
#endif
	last_lo = bench_cyc();
	hi = 0U;
	bench_time_reset_buffer();
}

uint64_t bench_time_now64(void)
{
	uint32_t key = bench_irq_lock();
	uint32_t lo = bench_cyc();
	if (lo < last_lo)
	{
		hi++;
	}
	last_lo = lo;
	uint64_t v = ((uint64_t)hi << 32) | lo;
	bench_irq_unlock(key);
	return v;
}

uint64_t bench_time_extend(uint32_t c)
{
	uint64_t now = bench_time_now64();
	uint32_t back = (uint32_t)now - c;   /* modular distance into the past */
	return now - back;
}

bool bench_time_push(const bench_sample_t *s)
{
	if (r_head - r_tail >= BENCH_SAMPLE_BUF)
	{
		r_dropped++;
		return false;
	}
	ring[r_head % BENCH_SAMPLE_BUF] = *s;
	r_head++;
	return true;
}

uint32_t bench_time_flush(uint32_t max_lines)
{
	uint32_t n = 0U;
	char a[21], b[21];
	while (r_tail != r_head && n < max_lines)
	{
		const bench_sample_t *s = &ring[r_tail % BENCH_SAMPLE_BUF];
		uint64_t ts = bench_time_extend(s->t_send);
		uint64_t tr = ts + (uint32_t)(s->t_recv - s->t_send);
		bench_logf("S %lu %u %u %u %s %s\n", (unsigned long)s->seq, (unsigned)s->slave,
		           (unsigned)s->work, (unsigned)s->status, bench_u64(a, ts), bench_u64(b, tr));
		r_tail++;
		n++;
	}
	return n;
}

uint32_t bench_time_pending(void)
{
	return r_head - r_tail;
}

uint32_t bench_time_dropped(void)
{
	return r_dropped;
}

void bench_time_reset_buffer(void)
{
	r_head = r_tail = r_dropped = 0U;
}
