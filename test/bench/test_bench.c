/* Host tests for bench/common: fault injection, W2 payload, command parser,
 * time/sample buffer, log format and the master/slave application with a
 * fake transport. Run from this directory: make run */

#include "bench_app.h"
#include "bench_cmd.h"
#include "bench_config.h"
#include "bench_fault.h"
#include "bench_load.h"
#include "bench_log.h"
#include "bench_time.h"
#include "check.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

int checks, failures;
extern char host_log[];
extern size_t host_log_len;
extern FILE *host_log_file;

static void log_clear(void)
{
	host_log_len = 0U;
	host_log[0] = '\0';
}

static int count_lines(const char *type)
{
	char pat[32];
	int n = 0;
	snprintf(pat, sizeof pat, " %s ", type);
	for (const char *p = host_log; (p = strstr(p, pat)) != NULL; p++) n++;
	return n;
}

static int count_status(unsigned long want)
{
	int n = 0;
	for (const char *p = host_log; (p = strstr(p, " S ")) != NULL; p++)
	{
		unsigned long seq, sl, w, stt;
		if (sscanf(p, " S %lu %lu %lu %lu", &seq, &sl, &w, &stt) == 4 && stt == want) n++;
	}
	return n;
}

/* ------------------------------------------------------- fake transport ---- */

typedef struct
{
	bool pending;
	uint32_t ready_ms;
	uint8_t buf[BENCH_RESP_MAX];
	uint16_t len;
	bool stale_pending;               /* deliver old[] before buf[] */
	uint8_t old[BENCH_RESP_MAX];
	uint16_t old_len;
} fake_q_t;
static uint32_t fake_stale_every;     /* every N-th response is preceded by a copy of the previous one */

static fake_q_t fq[3];
static uint32_t fake_delay_ms[3] = {57, 57, 57};
static uint32_t fake_drop_every;      /* every N-th request is never answered */
static uint32_t fake_corrupt_every;   /* every N-th response has one byte flipped */
static uint32_t fake_count;
static uint32_t fake_busy_once;
static uint32_t reinit_calls;
static uint8_t slave_req[BENCH_RESP_MAX];
static uint16_t slave_req_len;
static bool slave_req_ready;
static uint8_t slave_reply[BENCH_RESP_MAX];
static uint16_t slave_reply_len;

int bench_transport_send(uint8_t slave, const uint8_t *buf, uint16_t len)
{
	if (fake_busy_once != 0U)
	{
		fake_busy_once--;
		return 1;
	}
	fake_count++;
	if (fake_drop_every != 0U && fake_count % fake_drop_every == 0U) return 0;
	fake_q_t *q = &fq[slave];
	if (fake_stale_every != 0U && fake_count % fake_stale_every == 0U && q->len == len)
	{
		memcpy(q->old, q->buf, q->len);
		q->old_len = q->len;
		q->stale_pending = true;
	}
	q->pending = true;
	q->ready_ms = bench_host_ms + fake_delay_ms[slave];
	if (len == 1U && buf[0] == BENCH_W1_REQUEST)
	{
		q->buf[0] = bench_slave_identity[slave];
		q->len = 1U;
	}
	else
	{
		memcpy(q->buf, buf, len);
		q->len = len;
	}
	if (fake_corrupt_every != 0U && fake_count % fake_corrupt_every == 0U) q->buf[q->len - 1U] ^= 0x01U;
	return 0;
}

int bench_transport_poll(uint8_t slave, uint8_t *buf, uint16_t cap, uint16_t *len)
{
	fake_q_t *q = &fq[slave];
	if (q->pending && q->stale_pending)
	{
		q->stale_pending = false;
		memcpy(buf, q->old, q->old_len);
		*len = q->old_len;
		(void)cap;
		return 1;
	}
	if (!q->pending || (int32_t)(bench_host_ms - q->ready_ms) < 0) return 0;
	q->pending = false;
	if (q->len > cap) return 0;
	memcpy(buf, q->buf, q->len);
	*len = q->len;
	return 1;
}

void bench_transport_abort(uint8_t slave)
{
	fq[slave].pending = false;
}

int bench_transport_slave_poll(uint8_t *buf, uint16_t cap, uint16_t *len)
{
	if (!slave_req_ready || slave_req_len > cap) return 0;
	slave_req_ready = false;
	memcpy(buf, slave_req, slave_req_len);
	*len = slave_req_len;
	return 1;
}

int bench_transport_slave_reply(const uint8_t *buf, uint16_t len)
{
	memcpy(slave_reply, buf, len);
	slave_reply_len = len;
	return 0;
}

void bench_transport_bus_reinit(void)
{
	reinit_calls++;
}

int bench_transport_counters(char *buf, size_t cap)
{
	return snprintf(buf, cap, "retx=0 nack=0 drop=0");
}

/* one 1 ms tick: 168 000 cycles */
static void tick(void)
{
	bench_host_ms++;
	bench_host_cyc += 168000U;
	bench_app_tick();
}

static void send_cmd(const char *s)
{
	bench_cmd_rx((const uint8_t *)s, (uint32_t)strlen(s));
}

/* ------------------------------------------------------------- fault ---- */

TEST(test_fault_bernoulli_rate)
{
	const double ps[] = {1e-2, 1e-3};
	const char *txt[] = {"1e-2", "1e-3"};
	bench_fault_init(true);
	for (int k = 0; k < 2; k++)
	{
		uint32_t ppb;
		CHECK(bench_parse_ppb(txt[k], &ppb));
		bench_fault_cfg_t c = {BENCH_FAULT_BERNOULLI, ppb, 0, BENCH_DIR_BOTH, 12345U};
		bench_fault_config(&c);
		const uint32_t n = 2000000U;
		for (uint32_t i = 0; i < n; i++) (void)bench_fault_tx_byte(0x55U);
		double exp_ = n * ps[k], sd = sqrt(n * ps[k] * (1.0 - ps[k]));
		double got = bench_fault_injected();
		printf("  p=%s injected=%.0f expected=%.0f sd=%.1f\n", txt[k], got, exp_, sd);
		CHECK(fabs(got - exp_) < 4.0 * sd);
		CHECK(bench_fault_bytes() == n);
		bench_fault_events_reset();
	}
}

TEST(test_fault_reproducible)
{
	static uint8_t a[100000], b[100000];
	bench_fault_init(true);
	bench_fault_cfg_t c = {BENCH_FAULT_BERNOULLI, 10000000U, 0, BENCH_DIR_BOTH, 777U};
	bench_fault_config(&c);
	for (int i = 0; i < 100000; i++) a[i] = bench_fault_tx_byte((uint8_t)i);
	bench_fault_config(&c);
	for (int i = 0; i < 100000; i++) b[i] = bench_fault_tx_byte((uint8_t)i);
	CHECK(memcmp(a, b, sizeof a) == 0);
	c.seed = 778U;
	bench_fault_config(&c);
	for (int i = 0; i < 100000; i++) b[i] = bench_fault_tx_byte((uint8_t)i);
	CHECK(memcmp(a, b, sizeof a) != 0);
	/* the corruption is XOR 0xFF */
	int flips = 0;
	for (int i = 0; i < 100000; i++)
	{
		if (a[i] != (uint8_t)i)
		{
			CHECK(a[i] == (uint8_t)(i ^ 0xFF));
			flips++;
		}
	}
	CHECK(flips > 800 && flips < 1200);
	bench_fault_events_reset();
}

TEST(test_fault_periodic_and_direction)
{
	bench_fault_init(true);
	bench_fault_cfg_t c = {BENCH_FAULT_PERIODIC, 0, 97U, BENCH_DIR_MASTER_TX, 1U};
	bench_fault_config(&c);
	int first = -1;
	for (int i = 0; i < 970; i++)
	{
		if (bench_fault_tx_byte(0x00U) != 0x00U && first < 0) first = i;
	}
	CHECK(bench_fault_injected() == 10U);
	CHECK(first == 96);
	CHECK(bench_fault_event_count(BENCH_EV_INJ) == 10U);
	/* master board, slave-only direction: nothing */
	c.dir = BENCH_DIR_SLAVE_TX;
	bench_fault_config(&c);
	for (int i = 0; i < 970; i++) (void)bench_fault_tx_byte(0x00U);
	CHECK(bench_fault_injected() == 0U);
	/* slave board, slave direction: injects */
	bench_fault_init(false);
	bench_fault_config(&c);
	for (int i = 0; i < 970; i++) (void)bench_fault_tx_byte(0x00U);
	CHECK(bench_fault_injected() == 10U);
	bench_fault_disable();
	CHECK(bench_fault_tx_byte(0x12U) == 0x12U);
	bench_fault_events_reset();
}

TEST(test_parse_ppb)
{
	uint32_t v = 0;
	CHECK(bench_parse_ppb("1e-3", &v) && v == 1000000U);
	CHECK(bench_parse_ppb("0.01", &v) && v == 10000000U);
	CHECK(bench_parse_ppb("1E-9", &v) && v == 1U);
	CHECK(bench_parse_ppb("1", &v) && v == 1000000000U);
	CHECK(bench_parse_ppb("0", &v) && v == 0U);
	CHECK(bench_parse_ppb("2.5e-4", &v) && v == 250000U);
	CHECK(!bench_parse_ppb("2", &v));
	CHECK(!bench_parse_ppb("abc", &v));
	CHECK(!bench_parse_ppb("1e", &v));
	CHECK(!bench_parse_ppb("", &v));
	CHECK(bench_fault_threshold(1000000000U) == 0xFFFFFFFFU);
	CHECK(bench_fault_threshold(0U) == 0U);
}

TEST(test_fault_events_flush)
{
	bench_time_init();
	bench_fault_init(true);
	log_clear();
	bench_fault_cfg_t c = {BENCH_FAULT_PERIODIC, 0, 2U, BENCH_DIR_BOTH, 1U};
	bench_fault_config(&c);
	for (int i = 0; i < 6; i++) (void)bench_fault_tx_byte(0x00U);
	CHECK(bench_fault_flush(10) == 3U);
	CHECK(count_lines("F") == 3);
	CHECK(strstr(host_log, "F INJ ") != NULL);
	CHECK(bench_fault_flush(10) == 0U);
	bench_fault_disable();
}

TEST(test_nrst_schedule)
{
	bench_fault_init(true);
	bench_fault_events_reset();
	bench_host_ms = 1000U;
	bench_fault_nrst_config(2000U, 5000U, 42U, bench_host_ms);
	uint32_t assert_at = 0, last_release = bench_host_ms, asserts = 0;
	uint32_t min_gap = 0xFFFFFFFFU, max_gap = 0;
	bool prev = false, held_ok = true;
	for (uint32_t t = 0; t < 200000U; t++)
	{
		bench_host_ms++;
		bench_fault_tick(bench_host_ms);
		if (bench_host_nrst && !prev)
		{
			asserts++;
			assert_at = bench_host_ms;
			uint32_t gap = bench_host_ms - last_release;
			if (gap < min_gap) min_gap = gap;
			if (gap > max_gap) max_gap = gap;
		}
		if (!bench_host_nrst && prev)
		{
			if (bench_host_ms - assert_at != 2000U) held_ok = false;
			last_release = bench_host_ms;
		}
		prev = bench_host_nrst;
	}
	printf("  resets=%u gap=[%u,%u] ms\n", asserts, min_gap, max_gap);
	CHECK(held_ok);
	CHECK(min_gap >= 2500U && max_gap <= 7500U);
	CHECK(asserts > 25U && asserts < 35U);
	CHECK(bench_fault_event_count(BENCH_EV_NRST_ASSERT) == asserts);
	bench_fault_nrst_release();
	CHECK(!bench_host_nrst);
	bench_fault_events_reset();
}

/* ---------------------------------------------------------------- W2 ---- */

TEST(test_w2_payload)
{
	static uint8_t a[BENCH_W2_LEN], b[BENCH_W2_LEN];
	uint32_t got = 0;
	bench_w2_fill(1234U, a, BENCH_W2_LEN);
	CHECK(bench_w2_check(1234U, a, BENCH_W2_LEN, &got) == BENCH_W2_OK && got == 1234U);
	bench_w2_fill(1234U, b, BENCH_W2_LEN);
	CHECK(memcmp(a, b, BENCH_W2_LEN) == 0);
	bench_w2_fill(1235U, b, BENCH_W2_LEN);
	CHECK(memcmp(a + 4, b + 4, BENCH_W2_LEN - 4) != 0);
	/* an old intact response */
	CHECK(bench_w2_check(1240U, a, BENCH_W2_LEN, &got) == BENCH_W2_STALE && got == 1234U);
	/* a response from the future cannot be legitimate */
	CHECK(bench_w2_check(1200U, a, BENCH_W2_LEN, NULL) == BENCH_W2_CORRUPT);
	/* every single-bit corruption is detected */
	int missed = 0;
	for (int i = 0; i < (int)BENCH_W2_LEN; i++)
	{
		memcpy(b, a, BENCH_W2_LEN);
		b[i] ^= 0x10U;
		if (bench_w2_check(1234U, b, BENCH_W2_LEN, NULL) == BENCH_W2_OK) missed++;
	}
	CHECK(missed == 0);
	CHECK(bench_w2_check(1234U, a, BENCH_W2_LEN - 1, NULL) == BENCH_W2_CORRUPT);
	/* seq 0 is valid too */
	bench_w2_fill(0U, a, BENCH_W2_LEN);
	CHECK(bench_w2_check(0U, a, BENCH_W2_LEN, NULL) == BENCH_W2_OK);
}

/* --------------------------------------------------------------- cmd ---- */

TEST(test_cmd_parse)
{
	bench_cmd_t c;
	CHECK(bench_cmd_parse("RUN E3 w=1,slaves=3,fm=bern,p=1e-3,fdir=both,fseed=7,warm=30 n=1000,ev=300 120 1200", &c) == BENCH_CMD_RUN);
	CHECK(strcmp(c.run.exp, "E3") == 0);
	CHECK(c.run.work == 1 && c.run.slaves_mask == 3 && c.run.fault_mode == BENCH_FAULT_BERNOULLI);
	CHECK(c.run.p_ppb == 1000000U && c.run.fault_dir == BENCH_DIR_BOTH && c.run.fault_seed == 7U);
	CHECK(c.run.warm_s == 30U && c.run.target_n == 1000U && c.run.target_ev == 300U);
	CHECK(c.run.min_s == 120U && c.run.max_s == 1200U);
	CHECK(strcmp(c.run.params, "w=1,slaves=3,fm=bern,p=1e-3,fdir=both,fseed=7,warm=30") == 0);
	CHECK(strcmp(c.run.target, "n=1000,ev=300") == 0);

	CHECK(bench_cmd_parse("RUN E1 - n=5000 300 1200", &c) == BENCH_CMD_RUN);
	CHECK(c.run.work == 1 && c.run.slaves_mask == 3 && c.run.pause_ms == BENCH_PAUSE_MS && c.run.warm_s == 30U);
	CHECK(c.run.fault_mode == BENCH_FAULT_NONE && c.run.target_ev == 0U);

	CHECK(bench_cmd_parse("RUN E4 hold=2000,hold_every=20,w=2 n=100 0 600", &c) == BENCH_CMD_RUN);
	CHECK(c.run.hold_ms == 2000U && c.run.hold_every == 20U && c.run.work == 2);
	CHECK(bench_cmd_parse("RUN E5 nrst=2000,nrst_mean=5000,nrst_seed=9 ev=100 0 1200", &c) == BENCH_CMD_RUN);
	CHECK(c.run.nrst_ms == 2000U && c.run.nrst_mean_ms == 5000U && c.run.nrst_seed == 9U && c.run.target_ev == 100U);
	CHECK(bench_cmd_parse("RUN E6 load=50,lprio=40 n=1000 120 1200", &c) == BENCH_CMD_RUN);
	CHECK(c.run.load_pct == 50U && c.run.load_prio == 40);
	CHECK(bench_cmd_parse("RUN E1 id=43,fm=per,n=97,fdir=s - 0 10", &c) == BENCH_CMD_RUN);
	CHECK(c.run.identity == 43U && c.run.period == 97U && c.run.fault_dir == BENCH_DIR_SLAVE_TX);

	CHECK(bench_cmd_parse("RUN E1 foo=1 n=1 0 1", &c) == BENCH_CMD_INVALID && strstr(c.err, "foo") != NULL);
	CHECK(bench_cmd_parse("RUN E1 p=3 n=1 0 1", &c) == BENCH_CMD_INVALID);
	CHECK(bench_cmd_parse("RUN E1 w=3 n=1 0 1", &c) == BENCH_CMD_INVALID);
	CHECK(bench_cmd_parse("RUN E1 w=1 n=1 10 5", &c) == BENCH_CMD_INVALID);
	CHECK(bench_cmd_parse("RUN E1 w=1 x=1 0 5", &c) == BENCH_CMD_INVALID);
	CHECK(bench_cmd_parse("RUN E1 w=1 n=1 0", &c) == BENCH_CMD_INVALID);
	CHECK(bench_cmd_parse("RUN E1 w1 n=1 0 5", &c) == BENCH_CMD_INVALID);
	CHECK(bench_cmd_parse("STOP", &c) == BENCH_CMD_STOP);
	CHECK(bench_cmd_parse("  STATUS  ", &c) == BENCH_CMD_STATUS);
	CHECK(bench_cmd_parse("CONFIG?", &c) == BENCH_CMD_CONFIG);
	CHECK(bench_cmd_parse("EVREMOTE 17", &c) == BENCH_CMD_EVREMOTE && c.value == 17U);
	CHECK(bench_cmd_parse("EVREMOTE", &c) == BENCH_CMD_INVALID);
	CHECK(bench_cmd_parse("RESET", &c) == BENCH_CMD_RESET);
	CHECK(bench_cmd_parse("RESET now", &c) == BENCH_CMD_INVALID);
	CHECK(bench_cmd_parse("HELLO", &c) == BENCH_CMD_INVALID);
	CHECK(bench_cmd_parse("", &c) == BENCH_CMD_NONE);
}

TEST(test_cmd_lines)
{
	char line[160];
	while (bench_cmd_get_line(line, sizeof line)) {}
	send_cmd("STA");
	CHECK(!bench_cmd_get_line(line, sizeof line));
	send_cmd("TUS\r\n\r\nSTOP\n");
	CHECK(bench_cmd_get_line(line, sizeof line) && strcmp(line, "STATUS") == 0);
	CHECK(bench_cmd_get_line(line, sizeof line) && strcmp(line, "STOP") == 0);
	CHECK(!bench_cmd_get_line(line, sizeof line));
	char big[200];
	memset(big, 'A', sizeof big);
	bench_cmd_rx((const uint8_t *)big, sizeof big);
	send_cmd("\nSTOP\n");
	CHECK(bench_cmd_get_line(line, sizeof line) && strcmp(line, "OVERFLOW") == 0);
	CHECK(bench_cmd_get_line(line, sizeof line) && strcmp(line, "STOP") == 0);
}

/* ------------------------------------------------------- time and log ---- */

TEST(test_time_and_log)
{
	char b[21];
	CHECK(strcmp(bench_u64(b, 0U), "0") == 0);
	CHECK(strcmp(bench_u64(b, 18446744073709551615ULL), "18446744073709551615") == 0);
	bench_host_cyc = 0xFFFFFF00U;
	bench_time_init();
	uint64_t t0 = bench_time_now64();
	bench_host_cyc = 0x00000100U;   /* wrapped */
	uint64_t t1 = bench_time_now64();
	CHECK(t1 - t0 == 0x200U);
	CHECK(bench_time_extend(0xFFFFFFF0U) == t1 - 0x110U);
	log_clear();
	uint32_t l0 = bench_log_lines();
	for (uint32_t i = 0; i < BENCH_SAMPLE_BUF + 3U; i++)
	{
		bench_sample_t s = {i, 0xFFFFFFF0U, 0x00000010U, 1, 1, 0};
		(void)bench_time_push(&s);
	}
	CHECK(bench_time_dropped() == 3U);
	CHECK(bench_time_flush(5) == 5U);
	CHECK(bench_log_lines() == l0 + 5U);
	char expect[64];
	snprintf(expect, sizeof expect, "@%u S 0 1 1 0 ", l0);
	CHECK(strncmp(host_log, expect, strlen(expect)) == 0);
	/* t_recv - t_send = 0x20 cycles across the wrap */
	unsigned long long ts, tr;
	CHECK(sscanf(host_log + strlen(expect), "%llu %llu", &ts, &tr) == 2 && tr - ts == 0x20U);
	CHECK(bench_load_busy_cycles(50, 168000000UL, 5) == 210000U);
	CHECK(bench_load_busy_cycles(0, 168000000UL, 5) == 0U);
}

/* -------------------------------------------------------- application ---- */

static int run_until_idle(uint32_t max_ticks)
{
	for (uint32_t i = 0; i < max_ticks; i++)
	{
		tick();
		if (!bench_app_running()) return (int)i;
	}
	return -1;
}

TEST(test_app_master_w1)
{
	char line[160];
	while (bench_cmd_get_line(line, sizeof line)) {}
	bench_host_ms = 0U;
	bench_host_cyc = 0U;
	memset(fq, 0, sizeof fq);
	fake_drop_every = 0U;
	fake_corrupt_every = 0U;
	log_clear();
	host_log_file = fopen("out/app_master_w1.log", "w");
	bench_app_init(BENCH_ROLE_MASTER, 0);
	CHECK(strstr(host_log, "BOOT role=master stack=") != NULL);
	send_cmd("RUN E1 w=1,slaves=3,warm=1 n=200 0 600\n");
	int t = run_until_idle(400000U);
	if (host_log_file) fclose(host_log_file);
	host_log_file = NULL;
	CHECK(t > 0);
	CHECK(strstr(host_log, "RUN_START exp=E1 ") != NULL);
	CHECK(strstr(host_log, "WARMUP_END") != NULL);
	CHECK(strstr(host_log, "RUN_END n=200 ev=0 reason=target n0=200 n1=200 n2=0 pass=400 fail=0") != NULL);
	CHECK(bench_host_gpio[BENCH_PIN_RUN] == 0U && bench_host_gpio[BENCH_PIN_RTT] == 0U);
	/* every sample: RTT = 57 ms (polled every tick) = 57 * 168000 cycles */
	int bad = 0, n = 0;
	for (const char *p = host_log; (p = strstr(p, " S ")) != NULL; p++)
	{
		unsigned long seq, sl, w, stt;
		unsigned long long ts, tr;
		if (sscanf(p, " S %lu %lu %lu %lu %llu %llu", &seq, &sl, &w, &stt, &ts, &tr) == 6)
		{
			n++;
			if (tr - ts != 57ULL * 168000ULL || stt != 0) bad++;
		}
	}
	printf("  samples=%d (incl. warm-up)\n", n);
	CHECK(n >= 400 && bad == 0);
}

TEST(test_app_master_faults)
{
	bench_host_ms = 0U;
	memset(fq, 0, sizeof fq);
	fake_drop_every = 7U;
	fake_corrupt_every = 0U;
	fake_count = 0U;
	fake_busy_once = 3U;
	log_clear();
	bench_app_init(BENCH_ROLE_MASTER, 0);
	send_cmd("RUN E1 w=1,slaves=1,warm=0 n=30 0 600\n");
	CHECK(run_until_idle(200000U) > 0);
	CHECK(strstr(host_log, "RUN_END n=30 ") != NULL);
	CHECK(strstr(host_log, " fail=4 ") != NULL);   /* requests 7,14,21,28 dropped -> timeouts */
	CHECK(count_status(1) == 4);   /* TIMEOUT samples */

	/* W2 with corrupted responses and a stopped run */
	memset(fq, 0, sizeof fq);
	fake_drop_every = 0U;
	fake_corrupt_every = 5U;
	fake_count = 0U;
	log_clear();
	host_log_file = fopen("out/app_master_w2.log", "w");
	send_cmd("RUN E2 w=2,slaves=3,warm=0 n=20 0 600\n");
	CHECK(run_until_idle(200000U) > 0);
	if (host_log_file) fclose(host_log_file);
	host_log_file = NULL;
	CHECK(strstr(host_log, "RUN_END n=20 ev=0 reason=target n0=20 n1=20 n2=0 pass=32 fail=8 corrupt=8") != NULL);

	/* W2 with an old (duplicated) response before every 4th real one: logged as L, not a failure */
	memset(fq, 0, sizeof fq);
	fake_corrupt_every = 0U;
	fake_stale_every = 4U;
	fake_count = 0U;
	log_clear();
	send_cmd("RUN E2 w=2,slaves=3,warm=0 n=20 0 600\n");
	CHECK(run_until_idle(200000U) > 0);
	fake_stale_every = 0U;
	CHECK(strstr(host_log, "pass=40 fail=0 corrupt=0 late=") != NULL);
	CHECK(count_lines("L") >= 8);
	CHECK(strstr(host_log, " late=0 ") == NULL);

	/* cap and stop */
	memset(fq, 0, sizeof fq);
	fake_corrupt_every = 0U;
	log_clear();
	send_cmd("RUN E1 w=1,warm=0 n=100000 0 2\n");
	CHECK(run_until_idle(100000U) > 0);
	CHECK(strstr(host_log, "reason=cap") != NULL);
	log_clear();
	send_cmd("RUN E1 w=1,warm=0 n=100000 0 600\n");
	for (int i = 0; i < 1000; i++) tick();
	send_cmd("STATUS\nSTOP\n");
	CHECK(run_until_idle(10000U) > 0);
	CHECK(strstr(host_log, "STATUS state=") != NULL);
	CHECK(strstr(host_log, "reason=stop") != NULL);
	log_clear();
	send_cmd("RUN E1 bad=1 n=1 0 1\n");
	tick();
	CHECK(strstr(host_log, "ERR unknown key bad") != NULL);
}

TEST(test_app_master_events)
{
	/* E4-like: holds every 5th cycle, target on events; E5-like: NRST events */
	bench_host_ms = 0U;
	memset(fq, 0, sizeof fq);
	fake_drop_every = 0U;
	fake_corrupt_every = 0U;
	reinit_calls = 0U;
	log_clear();
	bench_app_init(BENCH_ROLE_MASTER, 0);
	send_cmd("RUN E4 w=1,warm=0,hold=100,hold_every=5 ev=10 0 600\n");
	CHECK(run_until_idle(200000U) > 0);
	CHECK(strstr(host_log, "RUN_END n=") != NULL && strstr(host_log, " ev=10 reason=target") != NULL);
	CHECK(count_lines("F HOLD_START") >= 10 && reinit_calls >= 10U);
	log_clear();
	send_cmd("RUN E5 w=1,warm=0,nrst=2000,nrst_mean=5000,nrst_seed=3 ev=5 0 600\n");
	CHECK(run_until_idle(400000U) > 0);
	CHECK(strstr(host_log, " ev=5 reason=target") != NULL);
	CHECK(count_lines("F NRST_ASSERT") == 5 && !bench_host_nrst);
	/* EVREMOTE adds the slaves' events */
	log_clear();
	send_cmd("RUN E3 w=1,warm=0 n=5,ev=50 0 600\n");
	for (int i = 0; i < 2000; i++) tick();
	send_cmd("EVREMOTE 50\n");
	CHECK(run_until_idle(100000U) > 0);
	CHECK(strstr(host_log, " ev=50 reason=target") != NULL);
}

TEST(test_app_slave)
{
	log_clear();
	bench_app_init(BENCH_ROLE_SLAVE, 1);
	CHECK(strstr(host_log, "BOOT role=slave") != NULL && strstr(host_log, "self=1") != NULL);
	send_cmd("RUN E1 id=43,fm=per,n=97,fdir=s - 0 10\n");
	tick();
	CHECK(strstr(host_log, "RUN_START exp=E1 ") != NULL && strstr(host_log, "id_ok=1") != NULL);
	slave_req[0] = BENCH_W1_REQUEST;
	slave_req_len = 1U;
	slave_req_ready = true;
	tick();
	CHECK(slave_reply_len == 1U && slave_reply[0] == 43U);
	bench_w2_fill(99U, slave_req, BENCH_W2_LEN);
	slave_req_len = BENCH_W2_LEN;
	slave_req_ready = true;
	tick();
	CHECK(slave_reply_len == BENCH_W2_LEN && memcmp(slave_reply, slave_req, BENCH_W2_LEN) == 0);
	slave_req[500] ^= 1U;
	slave_req_ready = true;
	tick();
	CHECK(slave_reply_len == BENCH_W2_LEN);   /* echoed even when bad */
	for (int i = 0; i < 1100; i++) tick();
	CHECK(strstr(host_log, "STAT inj=0 bytes=0 req=3 reqbad=1") != NULL);
	send_cmd("STOP\n");
	tick();
	tick();
	CHECK(strstr(host_log, "RUN_END n=3 ev=0 reason=stop reqbad=1") != NULL);
	log_clear();
	send_cmd("RUN E1 id=44 - 0 10\n");
	tick();
	CHECK(strstr(host_log, "id_ok=0") != NULL);
	send_cmd("STOP\n");
	tick();
	tick();
}

TEST(test_reset_command)
{
	log_clear();
	bench_app_init(BENCH_ROLE_MASTER, 0);
	uint32_t r0 = bench_host_resets;
	send_cmd("RUN E1 w=1,warm=0 n=100000 0 600\nRESET\n");
	tick();
	CHECK(strstr(host_log, "ERR busy (STOP first)") != NULL);   /* refused during a run */
	for (int i = 0; i < 100; i++) tick();
	CHECK(bench_host_resets == r0);
	send_cmd("STOP\n");
	CHECK(run_until_idle(10000U) > 0);
	send_cmd("RESET\n");
	tick();
	CHECK(strstr(host_log, "OK reset") != NULL);
	for (int i = 0; i < 40; i++) tick();
	CHECK(bench_host_resets == r0);                  /* not before the delay */
	for (int i = 0; i < 20; i++) tick();
	CHECK(bench_host_resets == r0 + 1U);
	for (int i = 0; i < 100; i++) tick();
	CHECK(bench_host_resets == r0 + 1U);             /* once */
}

int main(void)
{
	RUN(test_fault_bernoulli_rate);
	RUN(test_fault_reproducible);
	RUN(test_fault_periodic_and_direction);
	RUN(test_parse_ppb);
	RUN(test_fault_events_flush);
	RUN(test_nrst_schedule);
	RUN(test_w2_payload);
	RUN(test_cmd_parse);
	RUN(test_cmd_lines);
	RUN(test_time_and_log);
	RUN(test_app_master_w1);
	RUN(test_app_master_faults);
	RUN(test_app_master_events);
	RUN(test_app_slave);
	RUN(test_reset_command);
	printf("%d checks, %d failures\n", checks, failures);
	return failures == 0 ? 0 : 1;
}
