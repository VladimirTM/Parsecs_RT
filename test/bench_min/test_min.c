/* Host tests of the MIN adapter (plan phase 4): one master and two slave
 * nodes, each with the real transport.c, min_chan.c, min_port.c and its own
 * min.c instances, linked over a simulated byte channel (sim_bp.c) that
 * moves K bytes per round, round-robin over the polled slaves, with byte
 * inversion (as bench_fault), dead links and selective corruption.
 *
 * Besides the adapter (segmentation, reassembly, busy, counters) it checks
 * empirically the behaviour of MIN used in the plan (H2b): no limit on the
 * number of retransmissions while the peer keeps talking, no retransmission
 * and no error signal while the peer is silent, and the shared payload ring
 * of min.c @ 40315e7 with two contexts in one instance. */
#include "bmin.h"
#include "sim.h"
#include "check.h"
#include "bench_host_port.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int checks, failures;
const uint8_t bench_slave_addr[3] = {0x08U, 0x09U, 0x0AU};

#ifndef TRANSPORT_FRAME_RETRANSMIT_TIMEOUT_MS
#define TRANSPORT_FRAME_RETRANSMIT_TIMEOUT_MS 50U
#endif
#ifndef TRANSPORT_IDLE_TIMEOUT_MS
#define TRANSPORT_IDLE_TIMEOUT_MS 1000U
#endif

/* ------------------------------------------------------------- nodes ---- */

typedef struct
{
	void (*init)(bench_role_t, uint8_t, const bp_ops_t *);
	void (*proto)(void);
	void (*link)(void);
	bmin_stats_t *(*stats)(uint8_t);
	struct min_context *(*ctx)(uint8_t);
	int (*send)(uint8_t, const uint8_t *, uint16_t);
	int (*poll)(uint8_t, uint8_t *, uint16_t, uint16_t *);
	int (*spoll)(uint8_t *, uint16_t, uint16_t *);
	int (*reply)(const uint8_t *, uint16_t);
	int (*counters)(char *, size_t);
	void (*handler)(uint8_t, uint8_t const *, uint8_t, uint8_t);
	uint8_t (*segment)(const uint8_t *, uint16_t, uint8_t, uint8_t[BMIN_SEG_MAX][BMIN_SEG_PAYLOAD], uint8_t[BMIN_SEG_MAX]);
} node_t;

#define DECL(p)                                                                         \
	void p##bmin_init(bench_role_t, uint8_t, const bp_ops_t *);                         \
	void p##bmin_protocol_tick(void);                                                   \
	void p##bmin_link_tick(void);                                                       \
	bmin_stats_t *p##bmin_stats(uint8_t);                                               \
	struct min_context *p##bmin_ctx(uint8_t);                                           \
	int p##bench_transport_send(uint8_t, const uint8_t *, uint16_t);                    \
	int p##bench_transport_poll(uint8_t, uint8_t *, uint16_t, uint16_t *);              \
	int p##bench_transport_slave_poll(uint8_t *, uint16_t, uint16_t *);                 \
	int p##bench_transport_slave_reply(const uint8_t *, uint16_t);                      \
	int p##bench_transport_counters(char *, size_t);                                    \
	void p##min_application_handler(uint8_t, uint8_t const *, uint8_t, uint8_t);        \
	uint8_t p##bmin_segment(const uint8_t *, uint16_t, uint8_t,                         \
	                        uint8_t[BMIN_SEG_MAX][BMIN_SEG_PAYLOAD], uint8_t[BMIN_SEG_MAX]); \
	static const node_t p##node = {p##bmin_init, p##bmin_protocol_tick, p##bmin_link_tick, \
	    p##bmin_stats, p##bmin_ctx, p##bench_transport_send, p##bench_transport_poll,     \
	    p##bench_transport_slave_poll, p##bench_transport_slave_reply,                    \
	    p##bench_transport_counters, p##min_application_handler, p##bmin_segment};

DECL(m_)
DECL(s0_)
DECL(s1_)

static const node_t *const M = &m_node;
static const node_t *const S[SIM_SLAVES] = {&s0_node, &s1_node};

/* ------------------------------------------------------- simulation ---- */

sim_t sim;

typedef struct
{
	uint32_t p_ppb;               /* byte inversion probability (both directions) */
	bool dead[SIM_SLAVES];        /* rounds to this slave fail (nothing moves, nothing lost) */
	bool hole[SIM_SLAVES];        /* rounds run but every byte is lost (both directions) */
	bool corrupt_big_m2s;         /* invert the first payload byte of master frames >= 100 B */
	uint32_t seed;
	uint32_t inverted;
} faults_t;
static faults_t flt;

/* master -> slave frame parser (frame lengths, selective corruption) */
typedef struct
{
	uint8_t aa;
	int idx;          /* -1: outside a frame */
	uint8_t id, len;
} parse_t;
static parse_t mp[SIM_SLAVES];
static uint8_t m2s_len_log[SIM_SLAVES][64];
static uint32_t m2s_len_n[SIM_SLAVES];

uint32_t sim_used(const sim_fifo_t *f) { return f->h - f->t; }

uint16_t sim_push(sim_fifo_t *f, const uint8_t *d, uint16_t n, uint32_t cap)
{
	uint16_t i = 0U;
	for (; i < n && sim_used(f) < cap; i++) f->buf[(f->h++) % SIM_FIFO] = d[i];
	return i;
}

uint16_t sim_pop(sim_fifo_t *f, uint8_t *d, uint16_t cap)
{
	uint16_t i = 0U;
	for (; i < cap && sim_used(f) > 0U; i++) d[i] = f->buf[(f->t++) % SIM_FIFO];
	return i;
}

static uint32_t rnd(void)
{
	flt.seed ^= flt.seed << 13;
	flt.seed ^= flt.seed >> 17;
	flt.seed ^= flt.seed << 5;
	return flt.seed;
}

static uint8_t fault_byte(uint8_t b)
{
	if (flt.p_ppb != 0U && (rnd() % 1000000000U) < flt.p_ppb)
	{
		flt.inverted++;
		return (uint8_t)(b ^ 0xFFU);
	}
	return b;
}

static uint8_t m2s_byte(uint8_t peer, uint8_t b)
{
	parse_t *p = &mp[peer];
	bool big = false;
	if (p->idx >= 0)
	{
		if (p->idx == 0) p->id = b;
		if (p->idx == 2 && (p->id & 0x80U) && p->id != 0xFFU && p->id != 0xFEU)
		{
			p->len = b;
			if (m2s_len_n[peer] < 64U) m2s_len_log[peer][m2s_len_n[peer]] = b;
			m2s_len_n[peer]++;
		}
		big = (p->idx == 3 && (p->id & 0x80U) && p->id != 0xFFU && p->len >= 100U);
		p->idx++;
	}
	p->aa = (b == 0xAAU) ? (uint8_t)(p->aa + 1U) : 0U;
	if (p->aa == 3U)
	{
		p->idx = 0;
		p->aa = 0U;
	}
	if (big && flt.corrupt_big_m2s) return (uint8_t)(b ^ 0xFFU);
	return fault_byte(b);
}

void sim_round(void)
{
	for (uint8_t i = 0U; i < 3U; i++)
	{
		uint8_t p = (uint8_t)((sim.next_peer + i) % 3U);
		if (!sim.peer_en[p]) continue;
		sim.next_peer = (uint8_t)((p + 1U) % 3U);
		sim.rounds[p]++;
		if (p >= SIM_SLAVES || flt.dead[p]) return;     /* NACK / dead slave: nothing moves */
		sim.rounds_ok[p]++;
		uint8_t b;
		for (uint8_t j = 0U; j < sim.k && sim_pop(&sim.m_tx[p], &b, 1U) == 1U; j++)
		{
			b = m2s_byte(p, b);
			if (!flt.hole[p]) (void)sim_push(&sim.s_rx[p], &b, 1U, SIM_FIFO);
		}
		for (uint8_t j = 0U; j < sim.k && sim_pop(&sim.s_tx[p], &b, 1U) == 1U; j++)
		{
			b = fault_byte(b);
			if (!flt.hole[p]) (void)sim_push(&sim.m_rx[p], &b, 1U, SIM_FIFO);
		}
		return;
	}
}

/* ------------------------------------------------- application model ---- */

#define W2_LEN 997U

static void w2_fill(uint32_t seq, uint8_t *b)
{
	uint32_t x = seq * 2654435761U + 1U;
	b[0] = (uint8_t)seq; b[1] = (uint8_t)(seq >> 8); b[2] = (uint8_t)(seq >> 16); b[3] = (uint8_t)(seq >> 24);
	for (uint16_t i = 4U; i < W2_LEN; i++)
	{
		x ^= x << 13; x ^= x >> 17; x ^= x << 5;
		b[i] = (uint8_t)x;
	}
}

typedef struct
{
	uint32_t pass, timeout, corrupt, late, busy_ticks;
	uint32_t lat_min, lat_max;
	uint64_t lat_sum;
} res_t;

static void slave_app(uint8_t i)
{
	static uint8_t buf[BMIN_MSG_MAX];
	uint16_t len;
	if (S[i]->spoll(buf, sizeof buf, &len) != 1) return;
	if (len == 1U && buf[0] == 0x01U)
	{
		uint8_t id = (uint8_t)(42U + i);
		(void)S[i]->reply(&id, 1U);
		return;
	}
	(void)S[i]->reply(buf, len);
}

static void tick(void)
{
	M->proto();
	M->link();
	for (uint8_t i = 0U; i < SIM_SLAVES; i++)
	{
		S[i]->proto();
		S[i]->link();
		slave_app(i);
	}
	bench_host_ms++;
}

static uint32_t seq_no = 1U;

/* One request to slave i, waiting like bench_app (no retry, FAIL at the timeout). */
static void request(uint8_t i, int work, res_t *r)
{
	static uint8_t req[BMIN_MSG_MAX], resp[BMIN_MSG_MAX];
	uint16_t len = 1U, rl = 0U;
	uint32_t seq = seq_no++;
	if (work == 2) { w2_fill(seq, req); len = W2_LEN; }
	else req[0] = 0x01U;
	const uint32_t timeout = (work == 2) ? 15000U : 2000U;
	/* late answers of earlier requests */
	while (M->poll(i, resp, sizeof resp, &rl) == 1) r->late++;
	const uint32_t t0 = bench_host_ms;
	while (M->send(i, req, len) == 1)
	{
		r->busy_ticks++;
		tick();
		if (bench_host_ms - t0 >= timeout) { r->timeout++; return; }
	}
	for (;;)
	{
		tick();
		while (M->poll(i, resp, sizeof resp, &rl) == 1)
		{
			bool ok;
			if (work == 2)
			{
				uint32_t got = (uint32_t)resp[0] | ((uint32_t)resp[1] << 8) | ((uint32_t)resp[2] << 16) | ((uint32_t)resp[3] << 24);
				if (rl == W2_LEN && got != seq && (int32_t)(seq - got) > 0) { r->late++; continue; }
				ok = (rl == W2_LEN) && memcmp(resp, req, W2_LEN) == 0;
			}
			else
			{
				ok = (rl == 1U) && resp[0] == (uint8_t)(42U + i);
			}
			if (!ok) { r->corrupt++; return; }
			uint32_t lat = bench_host_ms - t0;
			r->pass++;
			r->lat_sum += lat;
			if (r->lat_min == 0U || lat < r->lat_min) r->lat_min = lat;
			if (lat > r->lat_max) r->lat_max = lat;
			return;
		}
		if (bench_host_ms - t0 >= timeout) { r->timeout++; return; }
	}
}

static void cycles(int work, uint32_t n, uint8_t mask, res_t r[SIM_SLAVES])
{
	for (uint32_t c = 0U; c < n; c++)
	{
		for (uint8_t i = 0U; i < SIM_SLAVES; i++)
		{
			if (mask & (1U << i)) request(i, work, &r[i]);
		}
		for (int k = 0; k < 10; k++) tick();     /* pause 10 ms */
	}
}

static void idle(uint32_t ms)
{
	for (uint32_t k = 0U; k < ms; k++) tick();
}

static void setup(uint8_t k)
{
	memset(&sim, 0, sizeof sim);
	memset(&flt, 0, sizeof flt);
	memset(mp, 0, sizeof mp);
	for (int i = 0; i < (int)SIM_SLAVES; i++) mp[i].idx = -1;
	memset(m2s_len_n, 0, sizeof m2s_len_n);
	flt.seed = 12345U;
	bench_host_ms = 1000U;
	(void)k;
	M->init(BENCH_ROLE_MASTER, 0U, NULL);
	S[0]->init(BENCH_ROLE_SLAVE, 0U, NULL);
	S[1]->init(BENCH_ROLE_SLAVE, 1U, NULL);
}

/* send, ticking through the adapter's "busy" (settle rounds, full FIFO) */
static int send_now(uint8_t i, const uint8_t *b, uint16_t len)
{
	int r;
	for (int k = 0; k < 200 && (r = M->send(i, b, len)) == 1; k++) tick();
	return r;
}

static uint32_t retx(const node_t *n, uint8_t port) { return n->stats(port)->retx; }

static void print_res(const char *what, const res_t *r)
{
	printf("    %-24s pass=%u timeout=%u corrupt=%u late=%u lat_ms min=%u mean=%.1f max=%u\n", what, r->pass, r->timeout,
	       r->corrupt, r->late, r->lat_min, r->pass ? (double)r->lat_sum / r->pass : 0.0, r->lat_max);
}

/* --------------------------------------------------------------- tests ---- */

TEST(test_segmentation)
{
	static uint8_t msg[BMIN_MSG_MAX], seg[BMIN_SEG_MAX][BMIN_SEG_PAYLOAD];
	uint8_t sl[BMIN_SEG_MAX];
	for (uint16_t i = 0U; i < sizeof msg; i++) msg[i] = (uint8_t)(i * 7U);
	CHECK(M->segment(msg, 1U, 3U, seg, sl) == 1U && sl[0] == 6U && seg[0][0] == 3U && seg[0][1] == 0x80U);
	CHECK(M->segment(msg, 0U, 0U, seg, sl) == 1U && sl[0] == 5U);
	CHECK(M->segment(msg, 245U, 0U, seg, sl) == 1U && sl[0] == 250U);
	CHECK(M->segment(msg, 246U, 0U, seg, sl) == 2U && sl[0] == 250U && sl[1] == 3U);
	/* W2: 4 x 250 + 10, as the 5 WIT PDUs of PARSECS */
	CHECK(M->segment(msg, W2_LEN, 9U, seg, sl) == 5U);
	CHECK(sl[0] == 250U && sl[1] == 250U && sl[2] == 250U && sl[3] == 250U && sl[4] == 10U);
	CHECK(seg[4][1] == (4U | 0x80U) && seg[3][1] == 3U);
	CHECK(M->segment(msg, BMIN_MSG_MAX, 0U, seg, sl) == 5U);
	CHECK(M->segment(msg, BMIN_MSG_MAX + 1U, 0U, seg, sl) == 0U);
	/* first data byte after the 3-byte message header */
	CHECK(M->segment(msg, W2_LEN, 0U, seg, sl) == 5U && seg[0][2] == (W2_LEN & 0xFFU) && seg[0][3] == (W2_LEN >> 8) &&
	      seg[0][5] == msg[0] && seg[1][2] == msg[245]);
}

TEST(test_reassembly_errors)
{
	setup(BMIN_BP_K);
	static uint8_t seg[BMIN_SEG_MAX][BMIN_SEG_PAYLOAD], msg[W2_LEN], out[BMIN_MSG_MAX];
	uint8_t sl[BMIN_SEG_MAX];
	uint16_t len;
	w2_fill(77U, msg);
	uint8_t n = M->segment(msg, W2_LEN, 5U, seg, sl);
	/* in order: delivered */
	for (uint8_t i = 0U; i < n; i++) M->handler(BMIN_ID, seg[i], sl[i], 0U);
	CHECK(M->poll(0U, out, sizeof out, &len) == 1 && len == W2_LEN && memcmp(out, msg, W2_LEN) == 0);
	/* a missing segment: nothing delivered, one error */
	uint32_t e0 = M->stats(0U)->seg_err;
	M->handler(BMIN_ID, seg[0], sl[0], 0U);
	M->handler(BMIN_ID, seg[2], sl[2], 0U);
	M->handler(BMIN_ID, seg[3], sl[3], 0U);
	M->handler(BMIN_ID, seg[4], sl[4], 0U);
	CHECK(M->poll(0U, out, sizeof out, &len) == 0);
	CHECK(M->stats(0U)->seg_err >= e0 + 1U);
	/* segment of another message in the middle */
	uint8_t other[BMIN_SEG_PAYLOAD];
	memcpy(other, seg[1], sl[1]);
	other[0] = 6U;
	M->handler(BMIN_ID, seg[0], sl[0], 0U);
	M->handler(BMIN_ID, other, sl[1], 0U);
	for (uint8_t i = 2U; i < n; i++) M->handler(BMIN_ID, seg[i], sl[i], 0U);
	CHECK(M->poll(0U, out, sizeof out, &len) == 0);
	/* wrong length in the message header */
	seg[0][2] ^= 1U;
	for (uint8_t i = 0U; i < n; i++) M->handler(BMIN_ID, seg[i], sl[i], 0U);
	CHECK(M->poll(0U, out, sizeof out, &len) == 0);
	/* another MIN identifier is ignored */
	uint32_t o = M->stats(0U)->other_id;
	M->handler(5U, seg[1], sl[1], 0U);
	CHECK(M->stats(0U)->other_id == o + 1U);
	/* queue of 2: the oldest goes when a third arrives */
	seg[0][2] ^= 1U;
	for (int rep = 0; rep < 3; rep++)
	{
		n = M->segment(msg, W2_LEN, (uint8_t)(10 + rep), seg, sl);
		msg[4] = (uint8_t)rep;
		n = M->segment(msg, W2_LEN, (uint8_t)(10 + rep), seg, sl);
		for (uint8_t i = 0U; i < n; i++) M->handler(BMIN_ID, seg[i], sl[i], 0U);
	}
	CHECK(M->stats(0U)->rx_drop == 1U);
	CHECK(M->poll(0U, out, sizeof out, &len) == 1 && out[4] == 1U);
	CHECK(M->poll(0U, out, sizeof out, &len) == 1 && out[4] == 2U);
	CHECK(M->poll(0U, out, sizeof out, &len) == 0);
}

TEST(test_w1_nominal)
{
	setup(BMIN_BP_K);
	res_t r[2] = {{0}};
	cycles(1, 500U, 3U, r);
	print_res("W1 comm", &r[0]);
	print_res("W1 mobility", &r[1]);
	CHECK(r[0].pass == 500U && r[1].pass == 500U);
	CHECK(r[0].timeout + r[1].timeout + r[0].corrupt + r[1].corrupt + r[0].late + r[1].late == 0U);
	CHECK(retx(M, 0U) == 0U && retx(M, 1U) == 0U && retx(S[0], 0U) == 0U && retx(S[1], 0U) == 0U);
	CHECK(M->stats(0U)->tx_frames == 500U && S[1]->stats(0U)->tx_frames == 500U);
	/* lossless channel: almost constant at K = 32; at K = 1 MIN's periodic ACKs
	 * (every TRANSPORT_ACK_RETRANSMIT_TIMEOUT_MS) take bus time and add outliers */
	if (BMIN_BP_K >= 32U) CHECK(r[0].lat_max - r[0].lat_min <= 2U);
	else CHECK(r[1].lat_max < 2U * r[1].lat_min);
	/* every W1 request is one MIN frame of 6 B */
	CHECK(m2s_len_n[0] == 500U && m2s_len_log[0][0] == 6U && m2s_len_log[0][63] == 6U);
	/* pm was never addressed, so never polled */
	CHECK(sim.rounds[2] == 0U && !sim.peer_en[2]);
	char line[160];
	M->counters(line, sizeof line);
	printf("    master C line: %s\n", line);
	CHECK(strstr(line, "retx=0 ") != NULL && strlen(line) < 120U);
}

TEST(test_w2_nominal)
{
	setup(BMIN_BP_K);
	res_t r[2] = {{0}};
	cycles(2, 30U, 3U, r);
	print_res("W2 comm", &r[0]);
	print_res("W2 mobility", &r[1]);
	CHECK(r[0].pass == 30U && r[1].pass == 30U);
	CHECK(r[0].corrupt + r[1].corrupt == 0U);
	/* 4 x 250 + 10 B per message, master to comm (new frames; the rest are retransmissions) */
	CHECK(M->stats(0U)->tx_frames - retx(M, 0U) == 150U);
	uint32_t odd = 0U, tens = 0U;
	for (uint32_t i = 0U; i < 64U; i++)
	{
		if (m2s_len_log[0][i] == 10U) tens++;
		else if (m2s_len_log[0][i] != 250U) odd++;
	}
	CHECK(odd == 0U && tens >= 5U && m2s_len_log[0][0] == 250U);
	printf("    W2 retransmissions: master->comm %u, comm->master %u (frame timeout %u ms)\n", retx(M, 0U), retx(S[0], 0U),
	       (unsigned)TRANSPORT_FRAME_RETRANSMIT_TIMEOUT_MS);
}

TEST(test_errors_no_silent_corruption)
{
	static const uint32_t ps[] = {1000000U, 10000000U};    /* 1e-3, 1e-2 */
	for (int w = 1; w <= 2; w++)
	{
		for (unsigned k = 0U; k < 2U; k++)
		{
			setup(BMIN_BP_K);
			flt.p_ppb = ps[k];
			flt.seed = 777U + k;
			res_t r[2] = {{0}};
			cycles(w, (w == 1) ? 2000U : 60U, 3U, r);
			char what[48];
			snprintf(what, sizeof what, "W%d p=%s", w, k ? "1e-2" : "1e-3");
			print_res(what, &r[0]);
			char line[160];
			M->counters(line, sizeof line);
			printf("    %-24s inverted=%u, master: %s\n", "", flt.inverted, line);
			CHECK(flt.inverted > 0U);
			CHECK(r[0].corrupt == 0U && r[1].corrupt == 0U);     /* CRC32 catches every inversion */
			if (w == 1 || k == 0U) CHECK(r[0].pass > 0U && r[1].pass > 0U);
			CHECK(M->stats(0U)->crc_fail + S[0]->stats(0U)->crc_fail + M->stats(0U)->eof_fail +
			      S[0]->stats(0U)->eof_fail + M->stats(0U)->len_drop + S[0]->stats(0U)->len_drop > 0U);
			CHECK(retx(M, 0U) + retx(S[0], 0U) > 0U);
			CHECK(M->stats(0U)->seg_err == 0U && S[0]->stats(0U)->seg_err == 0U);
		}
	}
}

TEST(test_busy_when_fifo_full)
{
	setup(BMIN_BP_K);
	static uint8_t req[W2_LEN];
	w2_fill(1U, req);
	res_t r[2] = {{0}};
	cycles(1, 1U, 3U, r);                    /* both slaves polled */
	flt.dead[0] = true;
	CHECK(M->send(0U, req, W2_LEN) == 0);
	idle(5U);
	CHECK(M->send(0U, req, W2_LEN) == 1);    /* 2 x 1010 B > 1024 B of MIN payload FIFO */
	CHECK(M->send(1U, req, W2_LEN) == 0);    /* the other port has its own FIFO and ring */
	flt.dead[0] = false;
	uint32_t t0 = bench_host_ms;
	while (M->send(0U, req, W2_LEN) == 1 && bench_host_ms - t0 < 20000U) tick();
	printf("    second W2 accepted after %u ms\n", bench_host_ms - t0);
	CHECK(bench_host_ms - t0 < 20000U);
	/* slave reply waits in the adapter while MIN's FIFO is full */
	setup(BMIN_BP_K);
	flt.dead[0] = true;
	CHECK(S[0]->reply(req, W2_LEN) == 0);
	CHECK(S[0]->reply(req, W2_LEN) == 0);    /* kept pending */
	CHECK(S[0]->ctx(0U)->transport_fifo.n_frames == 5U);
	CHECK(S[0]->reply(req, W2_LEN) == 0);    /* replaces the pending one */
	CHECK(S[0]->stats(0U)->tx_drop == 1U);
}

TEST(test_peer_idle_disable)
{
	setup(BMIN_BP_K);
	res_t r[2] = {{0}};
	cycles(1, 10U, 3U, r);
	CHECK(sim.peer_en[0] && sim.peer_en[1] && !sim.peer_en[2]);
	cycles(1, 3000U, 1U, r);                 /* only comm for > 5 s */
	CHECK(sim.peer_en[0] && !sim.peer_en[1]);
	uint32_t r1 = sim.rounds[1];
	cycles(1, 50U, 1U, r);
	CHECK(sim.rounds[1] == r1);              /* comm now gets every round */
	cycles(1, 10U, 3U, r);
	CHECK(sim.peer_en[1] && r[1].timeout == 0U);
}

/* H2b, part 1: frames that never get through are retransmitted without any
 * limit as long as the peer keeps talking; MIN never reports a failure. */
TEST(test_no_retransmission_limit)
{
	setup(BMIN_BP_K);
	static uint8_t req[W2_LEN];
	w2_fill(1U, req);
	flt.corrupt_big_m2s = true;               /* the 4 full segments never arrive intact */
	CHECK(send_now(0U, req, W2_LEN) == 0);
	idle(60000U);
	uint32_t a = retx(M, 0U);
	idle(60000U);
	uint32_t b = retx(M, 0U);
	uint16_t len;
	static uint8_t out[BMIN_MSG_MAX];
	printf("    retransmissions after 60 s: %u, after 120 s: %u; frames still queued: %u\n", a, b,
	       M->ctx(0U)->transport_fifo.n_frames);
	CHECK(a > 100U && b > a + 100U);          /* still growing: no limit */
	CHECK(M->ctx(0U)->transport_fifo.n_frames == 5U);
	CHECK(S[0]->spoll(out, sizeof out, &len) == 0);
	/* the link heals: delivered */
	flt.corrupt_big_m2s = false;
	uint32_t t0 = bench_host_ms;
	idle(BMIN_BP_K >= 32U ? 2000U : 15000U);
	CHECK(M->ctx(0U)->transport_fifo.n_frames == 0U);
	printf("    after the fault ends: request delivered and echoed back within %u ms\n", bench_host_ms - t0);
	CHECK(M->poll(0U, out, sizeof out, &len) == 1 && len == W2_LEN && memcmp(out, req, W2_LEN) == 0);
}

/* H2b, part 2: with a silent peer MIN stops retransmitting after
 * TRANSPORT_IDLE_TIMEOUT_MS, keeps the frame and reports nothing. If the
 * bytes were lost meanwhile, nothing moves after the peer is back until new
 * traffic is queued; if they only waited in the byte channel (failed rounds,
 * as with i2c_bytepipe), they flow again by themselves. */
static void silent_peer(bool lost)
{
	setup(BMIN_BP_K);
	res_t r[2] = {{0}};
	cycles(1, 5U, 1U, r);
	if (lost) flt.hole[0] = true;
	else flt.dead[0] = true;
	uint8_t req = 0x01U;
	CHECK(M->send(0U, &req, 1U) == 0);
	idle(TRANSPORT_IDLE_TIMEOUT_MS + 500U);
	uint32_t a = retx(M, 0U);
	idle(30000U);
	uint32_t b = retx(M, 0U);
	printf("    %s: retransmissions in the first %u ms: %u, in the next 30 s: %u\n", lost ? "bytes lost" : "rounds fail",
	       (unsigned)(TRANSPORT_IDLE_TIMEOUT_MS + 500U), a, b - a);
	CHECK(a >= 1U && b == a);
	CHECK(M->ctx(0U)->transport_fifo.n_frames == 1U);
	flt.hole[0] = flt.dead[0] = false;
	idle(10000U);
	uint16_t len;
	uint8_t out[8];
	uint32_t stuck = M->ctx(0U)->transport_fifo.n_frames;
	int got0 = 0;
	while (M->poll(0U, out, sizeof out, &len) == 1) got0++;
	printf("    peer back for 10 s, no new traffic: %u frame(s) still queued, %d answer(s)\n", stuck, got0);
	if (lost) CHECK(stuck == 1U && got0 == 0);
	else CHECK(stuck == 0U && got0 == 1);
	CHECK(send_now(0U, &req, 1U) == 0);
	idle(500U);
	int got = 0;
	while (M->poll(0U, out, sizeof out, &len) == 1) got++;
	printf("    after a new request: %d answer(s)\n", got);
	CHECK(got == (lost ? 2 : 1));
}

TEST(test_silent_peer_lost) { silent_peer(true); }
TEST(test_silent_peer_waiting) { silent_peer(false); }

/* E5: mobility rebooted (NRST 2 s). With the RESET each node sends at boot
 * the link recovers; without it (the RESET bytes thrown away here) every
 * later request to mobility fails. comm is not disturbed in either case. */
static void node_reset(bool with_reset)
{
	setup(BMIN_BP_K);
	res_t r[2] = {{0}};
	cycles(1, 100U, 3U, r);
	flt.dead[1] = true;
	cycles(1, 1U, 3U, r);                     /* reset begins */
	sim.s_rx[1].t = sim.s_rx[1].h;            /* the reboot loses everything */
	sim.s_tx[1].t = sim.s_tx[1].h;
	S[1]->init(BENCH_ROLE_SLAVE, 1U, NULL);
	if (!with_reset) sim.s_tx[1].t = sim.s_tx[1].h;
	uint32_t t_rel = bench_host_ms + 2000U;
	while (bench_host_ms < t_rel)
	{
		res_t tmp[2] = {{0}};
		cycles(1, 1U, 3U, tmp);
		r[0].pass += tmp[0].pass;
		r[0].timeout += tmp[0].timeout;
	}
	flt.dead[1] = false;
	res_t after[2] = {{0}};
	cycles(1, 100U, 3U, after);
	printf("    %s: comm %u/%u PASS during+after, mobility after release: pass=%u timeout=%u late=%u\n",
	       with_reset ? "RESET at boot" : "no RESET", r[0].pass + after[0].pass - 100U,
	       r[0].pass + after[0].pass + r[0].timeout + after[0].timeout - 100U, after[1].pass, after[1].timeout,
	       after[1].late);
	CHECK(r[0].timeout + after[0].timeout == 0U);
	if (with_reset) CHECK(after[1].pass >= 95U && after[1].timeout <= 2U);
	else CHECK(after[1].pass == 0U);
}

TEST(test_node_reset_with_boot_reset) { node_reset(true); }
TEST(test_node_reset_without_boot_reset) { node_reset(false); }

/* min.c @ 40315e7: two contexts in one instance share payloads_ring_buffer. */
void d_p0_min_init_context(struct min_context *self, uint8_t port);
bool d_p0_min_queue_frame(struct min_context *self, uint8_t min_id, uint8_t const *payload, uint8_t payload_len);
void d_p0_min_poll(struct min_context *self, uint8_t const *buf, uint32_t buf_len);
static sim_fifo_t d_tx[3];
static uint8_t d_got[3][BMIN_SEG_PAYLOAD];
static uint8_t d_got_len[3];
uint16_t d_min_tx_space(uint8_t port) { (void)port; return 1024U; }
void d_min_tx_start(uint8_t port) { (void)port; }
void d_min_tx_finished(uint8_t port) { (void)port; }
void d_min_tx_byte(uint8_t port, uint8_t b) { (void)sim_push(&d_tx[port], &b, 1U, SIM_FIFO); }
uint32_t d_min_time_ms(void) { return bench_host_ms; }
void d_min_debug_print(const char *msg, ...) { (void)msg; }
void d_min_application_handler(uint8_t id, uint8_t const *p, uint8_t len, uint8_t port)
{
	(void)id;
	memcpy(d_got[port], p, len);
	d_got_len[port] = len;
}

TEST(test_shared_payload_ring_defect)
{
	static struct min_context a, b, rx;
	uint8_t pa[100], pb[100], buf[512];
	memset(pa, 'A', sizeof pa);
	memset(pb, 'B', sizeof pb);
	memset(d_tx, 0, sizeof d_tx);
	d_p0_min_init_context(&a, 0U);
	d_p0_min_init_context(&b, 1U);
	d_p0_min_init_context(&rx, 2U);
	CHECK(d_p0_min_queue_frame(&a, 1U, pa, sizeof pa));
	CHECK(d_p0_min_queue_frame(&b, 1U, pb, sizeof pb));      /* same offset 0 of the shared ring */
	d_p0_min_poll(&a, NULL, 0U);                               /* port 0 sends its frame now */
	uint16_t n = sim_pop(&d_tx[0], buf, sizeof buf);
	d_p0_min_poll(&rx, buf, n);                                /* a receiver checks the CRC */
	CHECK(d_got_len[2] == 100U);
	bool overwritten = d_got_len[2] == 100U && memcmp(d_got[2], pb, 100U) == 0;
	printf("    port 0 queued 'A' x 100, the receiver accepted (CRC OK) '%c' x 100\n", d_got[2][0]);
	CHECK(overwritten);                                        /* the defect the per-port build avoids */
}

int main(void)
{
	printf("MIN adapter host tests, config %s, byte channel K=%u, frame timeout %u ms, idle timeout %u ms\n",
	       BENCH_CONFIG, (unsigned)BMIN_BP_K, (unsigned)TRANSPORT_FRAME_RETRANSMIT_TIMEOUT_MS,
	       (unsigned)TRANSPORT_IDLE_TIMEOUT_MS);
	RUN(test_segmentation);
	RUN(test_reassembly_errors);
	RUN(test_w1_nominal);
	RUN(test_w2_nominal);
	RUN(test_errors_no_silent_corruption);
	RUN(test_busy_when_fifo_full);
	RUN(test_peer_idle_disable);
	RUN(test_no_retransmission_limit);
	RUN(test_silent_peer_lost);
	RUN(test_silent_peer_waiting);
	RUN(test_node_reset_with_boot_reset);
	RUN(test_node_reset_without_boot_reset);
	RUN(test_shared_payload_ring_defect);
	printf("%d checks, %d failures\n", checks, failures);
	return failures ? 1 : 0;
}
