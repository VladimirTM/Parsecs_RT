/* Host test of i2c_bytepipe: one master and two slave instances on a
 * simulated I2C bus (HAL replaced by bp_ops_t callbacks), with failed rounds,
 * an absent peer, hung rounds and K = 32 / K = 1. */

#include "i2c_bytepipe.h"
#include "bench_fault.h"
#include "check.h"

#include <stdlib.h>
#include <string.h>

int checks, failures;

typedef struct
{
	void (*init)(const bp_config_t *, const bp_ops_t *);
	uint16_t (*write)(uint8_t, const uint8_t *, uint16_t);
	uint16_t (*read)(uint8_t, uint8_t *, uint16_t);
	void (*mtick)(uint32_t);
	void (*stick)(uint32_t);
	void (*m_wdone)(void);
	void (*m_rdone)(void);
	void (*m_err)(int);
	void (*s_addr)(bool);
	void (*s_rxdone)(void);
	void (*s_listen)(void);
	void (*s_err)(int);
	const bp_stats_t *(*stats)(uint8_t);
	void (*set_k)(uint8_t);
} inst_t;

#define DECL(p)                                                            \
	void p##bp_init(const bp_config_t *, const bp_ops_t *);                \
	uint16_t p##bp_write(uint8_t, const uint8_t *, uint16_t);              \
	uint16_t p##bp_read(uint8_t, uint8_t *, uint16_t);                     \
	void p##bp_master_tick(uint32_t);                                      \
	void p##bp_slave_tick(uint32_t);                                       \
	void p##bp_on_master_write_done(void);                                 \
	void p##bp_on_master_read_done(void);                                  \
	void p##bp_on_master_error(int);                                       \
	void p##bp_on_slave_addr(bool);                                        \
	void p##bp_on_slave_rx_done(void);                                     \
	void p##bp_on_slave_listen_done(void);                                 \
	void p##bp_on_slave_error(int);                                        \
	const bp_stats_t *p##bp_stats(uint8_t);                                \
	void p##bp_set_k(uint8_t);                                             \
	static const inst_t p##inst = {p##bp_init, p##bp_write, p##bp_read, p##bp_master_tick, \
	    p##bp_slave_tick, p##bp_on_master_write_done, p##bp_on_master_read_done,            \
	    p##bp_on_master_error, p##bp_on_slave_addr, p##bp_on_slave_rx_done,                 \
	    p##bp_on_slave_listen_done, p##bp_on_slave_error, p##bp_stats, p##bp_set_k};

DECL(m_)
DECL(s0_)
DECL(s1_)

/* ------------------------------------------------------- simulated bus ---- */

typedef enum { F_NONE, F_ADDR_NACK, F_WRITE_BREAK, F_READ_BREAK, F_HANG } fail_t;

typedef struct
{
	const inst_t *in;
	uint8_t addr;
	uint8_t *rx_buf;
	uint16_t rx_cap, rx_got;
	bool rx_on;
	const uint8_t *tx_buf;
	uint16_t tx_len, tx_rem;
	bool listening;
} sim_slave_t;

static sim_slave_t sl[2];
static int cur = -1;            /* slave whose ops are being called */
static int fail_pct;            /* probability of a failed round, percent */
static fail_t forced = F_NONE;
static uint32_t hung;
static uint32_t round_bytes_w[2], max_write_data;

static sim_slave_t *find(uint8_t a)
{
	for (int i = 0; i < 2; i++)
		if (sl[i].addr == a) return &sl[i];
	return NULL;
}

static fail_t draw(void)
{
	if (forced != F_NONE) return forced;
	if (fail_pct == 0 || rand() % 100 >= fail_pct) return F_NONE;
	return (fail_t)(1 + rand() % 3);
}

static fail_t round_fail;

/* slave-side ops: act on sl[cur] */
static int s_listen(void) { sl[cur].listening = true; return 0; }
static int s_rx_start(uint8_t *b, uint16_t n)
{
	sl[cur].rx_buf = b; sl[cur].rx_cap = n; sl[cur].rx_got = 0; sl[cur].rx_on = true;
	return 0;
}
static uint16_t s_rx_stop(void)
{
	sl[cur].rx_on = false;
	return (uint16_t)(sl[cur].rx_cap - sl[cur].rx_got);
}
static int s_tx_start(const uint8_t *b, uint16_t n)
{
	sl[cur].tx_buf = b; sl[cur].tx_len = n; sl[cur].tx_rem = n;
	return 0;
}
static uint16_t s_tx_remaining(void) { return sl[cur].tx_rem; }

/* master-side ops: drive the addressed slave synchronously */
static int m_write(uint8_t a, const uint8_t *b, uint16_t n)
{
	sim_slave_t *s = find(a);
	round_fail = draw();
	if (round_fail == F_HANG) { hung++; return 0; }      /* never completes */
	if (s == NULL || round_fail == F_ADDR_NACK)
	{
		m_inst.m_err(BP_ERR_AF);
		return 0;
	}
	int idx = (int)(s - sl);
	if (n - 1U > max_write_data) max_write_data = n - 1U;
	cur = idx;
	s->listening = false;
	s->in->s_addr(true);
	uint16_t send = n;
	if (round_fail == F_WRITE_BREAK) send = (uint16_t)(rand() % n);
	for (uint16_t i = 0; i < send && s->rx_on && s->rx_got < s->rx_cap; i++)
	{
		s->rx_buf[s->rx_got++] = b[i];
		if (s->rx_got == s->rx_cap) s->in->s_rxdone();
	}
	if (round_fail == F_WRITE_BREAK)
	{
		s->in->s_listen();      /* STOP after the error */
		cur = -1;
		m_inst.m_err(BP_ERR_OTHER);
		return 0;
	}
	round_bytes_w[idx] += n;
	cur = -1;
	m_inst.m_wdone();
	return 0;
}

static int m_read(uint8_t a, uint8_t *b, uint16_t n)
{
	sim_slave_t *s = find(a);
	cur = (int)(s - sl);
	s->in->s_addr(false);       /* repeated START, read */
	uint16_t take = n;
	if (round_fail == F_READ_BREAK) take = (uint16_t)(rand() % n);
	for (uint16_t i = 0; i < take && i < s->tx_len; i++)
	{
		b[i] = s->tx_buf[i];
		s->tx_rem--;
	}
	s->in->s_listen();          /* NACK of the last byte, or STOP */
	cur = -1;
	if (round_fail == F_READ_BREAK) m_inst.m_err(BP_ERR_OTHER);
	else m_inst.m_rdone();
	return 0;
}

static uint32_t aborts;
static void m_abort(void) { aborts++; }

static const bp_ops_t ops = {m_write, m_read, m_abort, s_listen, s_rx_start, s_rx_stop, s_tx_start, s_tx_remaining};

/* ------------------------------------------------------------ streams ---- */

typedef struct { uint32_t sent, recvd, errors; uint32_t gen_seed, chk_seed; } stream_t;

static uint8_t next_byte(uint32_t *s)
{
	*s = *s * 1103515245U + 12345U;
	return (uint8_t)(*s >> 16);
}

static void pump(stream_t *st, const inst_t *tx, uint8_t tx_peer, const inst_t *rx, uint8_t rx_peer)
{
	uint8_t buf[64];
	uint32_t s = st->gen_seed;
	uint16_t n = (uint16_t)(rand() % 40);
	for (uint16_t i = 0; i < n; i++) buf[i] = next_byte(&s);
	uint16_t acc = tx->write(tx_peer, buf, n);
	/* only the accepted bytes advance the generator */
	for (uint16_t i = 0; i < acc; i++) (void)next_byte(&st->gen_seed);
	st->sent += acc;
	uint16_t r = rx->read(rx_peer, buf, sizeof buf);
	for (uint16_t i = 0; i < r; i++)
	{
		if (buf[i] != next_byte(&st->chk_seed)) st->errors++;
	}
	st->recvd += r;
}

static void setup(uint8_t k, bool fault)
{
	bp_config_t mc = {true, k, 3, {0x08, 0x09, 0x0A}, fault};
	bp_config_t sc = {false, k, 1, {0}, false};
	memset(sl, 0, sizeof sl);
	sl[0].in = &s0_inst; sl[0].addr = 0x08;
	sl[1].in = &s1_inst; sl[1].addr = 0x09;
	cur = 0; s0_inst.init(&sc, &ops);
	cur = 1; s1_inst.init(&sc, &ops);
	cur = -1;
	m_inst.init(&mc, &ops);
	max_write_data = 0;
}

static void run(uint32_t ticks, stream_t st[4])
{
	for (uint32_t t = 1; t <= ticks; t++)
	{
		pump(&st[0], &m_inst, 0, &s0_inst, 0);   /* master -> comm */
		pump(&st[1], &m_inst, 1, &s1_inst, 0);   /* master -> mobility */
		pump(&st[2], &s0_inst, 0, &m_inst, 0);   /* comm -> master */
		pump(&st[3], &s1_inst, 0, &m_inst, 1);   /* mobility -> master */
		m_inst.mtick(t);
		cur = 0; s0_inst.stick(t);
		cur = 1; s1_inst.stick(t);
		cur = -1;
	}
	/* drain */
	for (uint32_t t = ticks + 1; t <= ticks + 40000; t++)
	{
		m_inst.mtick(t);
		cur = 0; s0_inst.stick(t);
		cur = 1; s1_inst.stick(t);
		cur = -1;
		uint8_t buf[64];
		const inst_t *rx[4] = {&s0_inst, &s1_inst, &m_inst, &m_inst};
		uint8_t rp[4] = {0, 0, 0, 1};
		for (int i = 0; i < 4; i++)
		{
			uint16_t r = rx[i]->read(rp[i], buf, sizeof buf);
			for (uint16_t j = 0; j < r; j++)
				if (buf[j] != next_byte(&st[i].chk_seed)) st[i].errors++;
			st[i].recvd += r;
		}
	}
}

static void init_streams(stream_t st[4])
{
	for (int i = 0; i < 4; i++)
	{
		memset(&st[i], 0, sizeof st[i]);
		st[i].gen_seed = st[i].chk_seed = 1000U + (uint32_t)i;
	}
}

TEST(test_lossless_clean_k32)
{
	stream_t st[4];
	init_streams(st);
	fail_pct = 0;
	srand(1);
	setup(32, false);
	run(20000, st);
	for (int i = 0; i < 4; i++)
	{
		printf("  stream %d sent=%u recvd=%u errors=%u\n", i, st[i].sent, st[i].recvd, st[i].errors);
		CHECK(st[i].errors == 0 && st[i].recvd == st[i].sent && st[i].sent > 50000U);
	}
	CHECK(max_write_data == 32U);
	CHECK(m_inst.stats(2)->nack_addr > 0U);       /* 0x0A is absent */
	CHECK(m_inst.stats(0)->rounds_err == 0U);
}

TEST(test_lossless_with_failures)
{
	stream_t st[4];
	init_streams(st);
	fail_pct = 15;
	srand(2);
	setup(32, false);
	run(20000, st);
	fail_pct = 0;
	for (int i = 0; i < 4; i++)
	{
		printf("  stream %d sent=%u recvd=%u errors=%u\n", i, st[i].sent, st[i].recvd, st[i].errors);
		CHECK(st[i].errors == 0 && st[i].recvd == st[i].sent);
	}
	const bp_stats_t *a = m_inst.stats(0);
	printf("  comm rounds ok=%u err=%u\n", a->rounds_ok, a->rounds_err);
	CHECK(a->rounds_err > 500U);
}

TEST(test_k1_and_bad_frame)
{
	stream_t st[4];
	init_streams(st);
	fail_pct = 0;
	srand(3);
	setup(1, false);
	run(3000, st);
	CHECK(max_write_data == 1U);
	for (int i = 0; i < 4; i++) CHECK(st[i].errors == 0 && st[i].recvd == st[i].sent);
	/* K=1, 3 peers: at most one byte per peer per 3 rounds */
	CHECK(m_inst.stats(0)->tx_bytes <= m_inst.stats(0)->rounds_ok);
	/* a write whose length byte does not match what arrived */
	uint32_t before = s0_inst.stats(0)->bad_frames;
	cur = 0;
	s0_inst.s_addr(true);
	sl[0].rx_buf[0] = 5;      /* claims 5 bytes, K = 1 */
	sl[0].rx_got = 2;
	s0_inst.s_addr(false);
	s0_inst.s_listen();
	cur = -1;
	CHECK(s0_inst.stats(0)->bad_frames == before + 1U);
}

TEST(test_hung_round_times_out)
{
	stream_t st[4];
	init_streams(st);
	fail_pct = 0;
	setup(32, false);
	forced = F_HANG;
	hung = aborts = 0;
	for (uint32_t t = 1; t <= 50; t++) m_inst.mtick(t);
	forced = F_NONE;
	/* rounds start at t = 1, 7, ..., 49; each is aborted BP_ROUND_TIMEOUT_MS later */
	CHECK(hung == 9U && aborts == 8U);
	uint32_t to = m_inst.stats(0)->timeouts + m_inst.stats(1)->timeouts + m_inst.stats(2)->timeouts;
	CHECK(to == 8U);
	run(2000, st);
	for (int i = 0; i < 4; i++) CHECK(st[i].errors == 0 && st[i].recvd == st[i].sent);
}

TEST(test_hold_stops_rounds_and_aborts)
{
	/* E4: while the bench holds SCL/SDA low the master neither starts a
	 * round nor aborts one (an abort re-initialises I2C1 and ends the hold). */
	stream_t st[4];
	init_streams(st);
	fail_pct = 0;
	setup(32, false);
	bench_fault_init(true);
	forced = F_HANG;
	hung = aborts = 0;
	m_inst.mtick(1);                         /* round started, never completes */
	CHECK(hung == 1U);
	bench_fault_hold_start(100U, 2U);
	CHECK(bench_fault_hold_active());
	for (uint32_t t = 2; t <= 101; t++)
	{
		bench_fault_tick(t);
		m_inst.mtick(t);
	}
	CHECK(hung == 1U && aborts == 0U);       /* nothing during 100 ms */
	bench_fault_tick(102);                   /* hold ends */
	CHECK(!bench_fault_hold_active());
	forced = F_NONE;
	m_inst.mtick(102);                       /* the cut round times out now */
	CHECK(aborts == 1U);
	run(2000, st);
	for (int i = 0; i < 4; i++) CHECK(st[i].errors == 0 && st[i].recvd == st[i].sent);
}

TEST(test_fault_injection_passes_through)
{
	stream_t st[4];
	init_streams(st);
	fail_pct = 0;
	srand(4);
	bench_fault_init(true);
	bench_fault_cfg_t c = {BENCH_FAULT_PERIODIC, 0, 97U, BENCH_DIR_MASTER_TX, 1U};
	bench_fault_config(&c);
	setup(32, true);
	run(5000, st);
	bench_fault_disable();
	uint32_t err = st[0].errors + st[1].errors;
	printf("  injected=%u corrupted bytes seen=%u\n", bench_fault_injected(), err);
	CHECK(bench_fault_injected() > 0U && err == bench_fault_injected());
	CHECK(st[2].errors == 0 && st[3].errors == 0);
	CHECK(bench_fault_bytes() == st[0].sent + st[1].sent);   /* only data bytes count */
}

int main(void)
{
	RUN(test_lossless_clean_k32);
	RUN(test_lossless_with_failures);
	RUN(test_k1_and_bad_frame);
	RUN(test_hung_round_times_out);
	RUN(test_hold_stops_rounds_and_aborts);
	RUN(test_fault_injection_passes_through);
	printf("%d checks, %d failures\n", checks, failures);
	return failures == 0 ? 0 : 1;
}
