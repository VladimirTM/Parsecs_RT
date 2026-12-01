/* bench_transport over MIN (plan phase 4).
 *
 * Messages are split into MIN transport frames of at most 250 B, the size of
 * a PARSECS WIT PDU (plan 3.2): message = length (2 B LE) + reserved (1 B) +
 * data, cut into 248-byte chunks, each chunk preceded by msg_no and
 * index | 0x80 on the last one. W2 (997 B) is 4 x 250 + 10 B of MIN payload,
 * the same split as PARSECS; W1 is one frame of 6 B.
 *
 * Nothing here retries or times out: retransmission is MIN's alone, the
 * application records a FAIL at its own timeout. A message is handed to MIN
 * only if all its segments fit in the transport FIFO at once; otherwise send
 * answers "busy" and bench_app tries again on the next tick (the slave keeps
 * one reply pending and retries it itself, since bench_app does not).
 *
 * Every function runs in myTestTask; min_application_handler is called from
 * min_poll in the same task, so nothing here needs a lock. */
#include "bmin.h"
#include "bench_app.h"
#include "bench_port.h"
#include "bench_probe.h"

#include <stdio.h>
#include <string.h>

#define NP   BMIN_N_INST
#define RXQ  2U

typedef struct
{
	bool active;
	uint8_t msg_no;
	uint8_t next_idx;
	uint16_t got;
	uint8_t buf[BMIN_MSG_HDR + BMIN_MSG_MAX];
} reasm_t;

typedef struct
{
	uint16_t len;
	uint8_t buf[BMIN_MSG_MAX];
} msg_t;

static bool master;
static uint8_t n_ports;
static struct min_context ctx[NP];
static bmin_stats_t stats[NP], stats_none;
static reasm_t ra[NP];
static msg_t rxq[NP][RXQ];
static uint8_t rxq_head[NP], rxq_n[NP];
static uint8_t tx_msg_no[NP];
static uint8_t seg[BMIN_SEG_MAX][BMIN_SEG_PAYLOAD];
static uint8_t seg_len[BMIN_SEG_MAX];

/* slave: reply waiting for room in the MIN FIFO */
static bool pend;
static uint16_t pend_len;
static uint8_t pend_buf[BMIN_MSG_MAX];

/* master: slaves polled by the byte channel */
static bool peer_on[NP], peer_settling[NP];
static uint32_t peer_last_ms[NP], peer_settle_ok[NP], peer_rx_ms[NP];

/* ------------------------------------------------------------ helpers ---- */

uint8_t bmin_segment(const uint8_t *msg, uint16_t len, uint8_t msg_no,
                     uint8_t out[BMIN_SEG_MAX][BMIN_SEG_PAYLOAD], uint8_t out_len[BMIN_SEG_MAX])
{
	if (len > BMIN_MSG_MAX) return 0U;
	const uint8_t hdr[BMIN_MSG_HDR] = {(uint8_t)(len & 0xFFU), (uint8_t)(len >> 8), 0U};
	const uint32_t total = BMIN_MSG_HDR + (uint32_t)len;
	const uint8_t n = (uint8_t)((total + BMIN_SEG_DATA - 1U) / BMIN_SEG_DATA);
	uint32_t pos = 0U;
	for (uint8_t i = 0U; i < n; i++)
	{
		uint32_t chunk = total - pos;
		if (chunk > BMIN_SEG_DATA) chunk = BMIN_SEG_DATA;
		out[i][0] = msg_no;
		out[i][1] = (uint8_t)(i | ((i + 1U == n) ? 0x80U : 0x00U));
		for (uint32_t j = 0U; j < chunk; j++, pos++)
		{
			out[i][BMIN_SEG_HDR + j] = (pos < BMIN_MSG_HDR) ? hdr[pos] : msg[pos - BMIN_MSG_HDR];
		}
		out_len[i] = (uint8_t)(BMIN_SEG_HDR + chunk);
	}
	return n;
}

static uint8_t peer_of(uint8_t port)
{
	return master ? port : 0U;
}

/* 0 = queued, 1 = no room now, -1 = cannot be sent */
static int queue_msg(uint8_t port, const uint8_t *buf, uint16_t len)
{
	if (port >= n_ports || len > BMIN_MSG_MAX) return -1;
	uint8_t n = bmin_segment(buf, len, tx_msg_no[port], seg, seg_len);
	uint32_t bytes = 0U;
	for (uint8_t i = 0U; i < n; i++) bytes += seg_len[i];
	const struct transport_fifo *f = &ctx[port].transport_fifo;
	if ((uint32_t)f->n_frames + n > TRANSPORT_FIFO_MAX_FRAMES ||
	    (uint32_t)f->n_ring_buffer_bytes + bytes > TRANSPORT_FIFO_MAX_FRAME_DATA)
	{
		return 1;
	}
	bmin_port_set_current(port);
	for (uint8_t i = 0U; i < n; i++)
	{
		if (!bmin_inst[port].queue(&ctx[port], BMIN_ID, seg[i], seg_len[i])) return -1;
	}
	tx_msg_no[port]++;
	return 0;
}

static void rx_push(uint8_t port, const uint8_t *data, uint16_t len)
{
	if (rxq_n[port] == RXQ)
	{
		stats[port].rx_drop++;                       /* keep the newest */
		rxq_head[port] = (uint8_t)((rxq_head[port] + 1U) % RXQ);
		rxq_n[port]--;
	}
	msg_t *m = &rxq[port][(rxq_head[port] + rxq_n[port]) % RXQ];
	memcpy(m->buf, data, len);
	m->len = len;
	rxq_n[port]++;
}

static int rx_pop(uint8_t port, uint8_t *buf, uint16_t cap, uint16_t *len)
{
	if (port >= n_ports || rxq_n[port] == 0U) return 0;
	msg_t *m = &rxq[port][rxq_head[port]];
	uint16_t n = (m->len < cap) ? m->len : cap;
	memcpy(buf, m->buf, n);
	*len = n;
	rxq_head[port] = (uint8_t)((rxq_head[port] + 1U) % RXQ);
	rxq_n[port]--;
	return 1;
}

/* --------------------------------------------------- MIN application ---- */

void min_application_handler(uint8_t min_id, uint8_t const *payload, uint8_t len, uint8_t port)
{
	if (port >= n_ports) return;
	bmin_stats_t *s = &stats[port];
	if (min_id != BMIN_ID)
	{
		s->other_id++;
		return;
	}
	if (len < BMIN_SEG_HDR)
	{
		s->seg_err++;
		return;
	}
	reasm_t *r = &ra[port];
	const uint8_t no = payload[0];
	const uint8_t idx = (uint8_t)(payload[1] & 0x7FU);
	const bool last = (payload[1] & 0x80U) != 0U;
	if (idx == 0U)
	{
		if (r->active) s->seg_err++;                 /* previous message never finished */
		r->active = true;
		r->msg_no = no;
		r->next_idx = 0U;
		r->got = 0U;
	}
	else if (!r->active || no != r->msg_no || idx != r->next_idx)
	{
		s->seg_err++;
		r->active = false;
		return;
	}
	const uint16_t d = (uint16_t)(len - BMIN_SEG_HDR);
	if ((uint32_t)r->got + d > sizeof r->buf)
	{
		s->seg_err++;
		r->active = false;
		return;
	}
	memcpy(&r->buf[r->got], &payload[BMIN_SEG_HDR], d);
	r->got = (uint16_t)(r->got + d);
	r->next_idx++;
	if (!last) return;
	r->active = false;
	if (r->got < BMIN_MSG_HDR)
	{
		s->seg_err++;
		return;
	}
	const uint16_t mlen = (uint16_t)(r->buf[0] | ((uint16_t)r->buf[1] << 8));
	if (mlen > BMIN_MSG_MAX || mlen != (uint16_t)(r->got - BMIN_MSG_HDR))
	{
		s->seg_err++;
		return;
	}
	rx_push(port, &r->buf[BMIN_MSG_HDR], mlen);
}

/* ---------------------------------------------------------- adapter ---- */

void bmin_init(bench_role_t role, uint8_t self_index, const bp_ops_t *ops)
{
	(void)self_index;   /* the slave's own I2C address is set by MX_I2C1_Init */
	master = (role == BENCH_ROLE_MASTER);
	n_ports = master ? (uint8_t)NP : 1U;
	memset(stats, 0, sizeof stats);
	memset(ra, 0, sizeof ra);
	memset(rxq_head, 0, sizeof rxq_head);
	memset(rxq_n, 0, sizeof rxq_n);
	memset(tx_msg_no, 0, sizeof tx_msg_no);
	memset(peer_on, 0, sizeof peer_on);
	memset(peer_settling, 0, sizeof peer_settling);
	pend = false;
	bmin_chan_init();
	bp_config_t cfg;
	memset(&cfg, 0, sizeof cfg);
	cfg.is_master = master;
	cfg.k = (uint8_t)BMIN_BP_K;
	cfg.n_peers = n_ports;
	for (uint8_t p = 0U; p < n_ports && p < BP_MAX_PEERS; p++) cfg.peer_addr[p] = bench_slave_addr[p];
	cfg.fault_inject = true;
	bp_init(&cfg, ops);
	for (uint8_t p = 0U; p < n_ports; p++)
	{
		bmin_port_set_current(p);
		bmin_inst[p].init(&ctx[p], p);
		/* Announce the (re)start with MIN's RESET frame (min_transport_reset,
		 * public API of the authors). Without it a rebooted node (E5) never
		 * resynchronises: it expects SEQ 0, the peer keeps sending SEQ n, every
		 * frame is dropped as a sequence mismatch and every ACK is spurious.
		 * The bytes wait in the byte channel until the peer is polled. */
		bmin_inst[p].reset(&ctx[p], true);
	}
	if (master)
	{
		/* a slave is polled from the first request the application sends it */
		for (uint8_t p = 0U; p < n_ports; p++) bp_set_peer_enabled(p, false);
	}
}

void bmin_protocol_tick(void)
{
	uint8_t buf[64];
	const uint32_t now = bench_port_ms();
	for (uint8_t p = 0U; p < n_ports; p++)
	{
		uint16_t n;
		bmin_port_set_current(p);
		do
		{
			n = bp_read(peer_of(p), buf, sizeof buf);
			if (n != 0U) peer_rx_ms[p] = now;
			bmin_inst[p].poll(&ctx[p], buf, n);     /* also with 0 bytes: MIN's timers */
		} while (n == sizeof buf);

		/* stop polling a slave only when nothing is left to exchange with it */
		if (master && peer_on[p] && now - peer_last_ms[p] >= BMIN_PEER_IDLE_MS &&
		    now - peer_rx_ms[p] >= BMIN_PEER_IDLE_MS && ctx[p].transport_fifo.n_frames == 0U)
		{
			bp_set_peer_enabled(p, false);
			peer_on[p] = false;
		}
	}
	if (!master && pend && queue_msg(0U, pend_buf, pend_len) != 1)
	{
		pend = false;
	}
}

void bmin_link_tick(void)
{
	if (master) bp_master_tick(bench_port_ms());
	else bp_slave_tick(bench_port_ms());
}

bmin_stats_t *bmin_stats(uint8_t port)
{
	return (port < NP) ? &stats[port] : &stats_none;
}

struct min_context *bmin_ctx(uint8_t port)
{
	return (port < n_ports) ? &ctx[port] : NULL;
}

uint8_t bmin_n_ports(void)
{
	return n_ports;
}

bool bmin_is_master(void)
{
	return master;
}

/* ------------------------------------------------ bench_transport ---- */

int bench_transport_send(uint8_t slave, const uint8_t *buf, uint16_t len)
{
	if (!master || slave >= n_ports) return -1;
	peer_last_ms[slave] = bench_port_ms();
	if (!peer_on[slave])
	{
		/* Both ends announce a boot with RESET. If our first request went out
		 * in the same round in which the slave's RESET comes in, the slave
		 * would accept it (SEQ 0) and we would then empty our FIFO on the
		 * RESET: the SEQ counters would disagree, a later request would be
		 * acknowledged without being delivered. So the slave is polled for a
		 * few rounds first and the application sees "busy" meanwhile. */
		bp_set_peer_enabled(slave, true);
		peer_on[slave] = true;
		peer_settling[slave] = true;
		peer_rx_ms[slave] = bench_port_ms();
		peer_settle_ok[slave] = bp_stats(slave)->rounds_ok + BMIN_SETTLE_ROUNDS;
	}
	if (peer_settling[slave])
	{
		if ((int32_t)(bp_stats(slave)->rounds_ok - peer_settle_ok[slave]) < 0) return 1;
		peer_settling[slave] = false;
	}
	return queue_msg(slave, buf, len);
}

int bench_transport_poll(uint8_t slave, uint8_t *buf, uint16_t cap, uint16_t *len)
{
	if (!master) return 0;
	return rx_pop(slave, buf, cap, len);
}

/* MIN has no notion of giving up on a frame and the application does not
 * retry, so a timeout changes nothing in the stack: MIN keeps retransmitting
 * and a late answer is reported by bench_app as an "L" line. */
void bench_transport_abort(uint8_t slave)
{
	(void)slave;
}

int bench_transport_slave_poll(uint8_t *buf, uint16_t cap, uint16_t *len)
{
	if (master) return 0;
	return rx_pop(0U, buf, cap, len);
}

int bench_transport_slave_reply(const uint8_t *buf, uint16_t len)
{
	if (master || len > BMIN_MSG_MAX) return -1;
	int r = queue_msg(0U, buf, len);
	if (r != 1) return r;
	if (pend) stats[0].tx_drop++;
	memcpy(pend_buf, buf, len);
	pend_len = len;
	pend = true;
	return 0;
}

int bench_transport_counters(char *buf, size_t cap)
{
	uint32_t retx = 0U, drop = 0U, crc = 0U, seqd = 0U, spack = 0U, segerr = 0U, bperr = 0U, ovf = 0U;
	for (uint8_t p = 0U; p < n_ports; p++)
	{
		const bmin_stats_t *s = &stats[p];
		const struct transport_fifo *f = &ctx[p].transport_fifo;
		retx += s->retx;
		drop += f->dropped_frames + s->rx_drop + s->tx_drop;
		crc += s->crc_fail + s->eof_fail + s->len_drop;
		seqd += f->sequence_mismatch_drop;
		spack += f->spurious_acks;
		segerr += s->seg_err + s->other_id;
		ovf += s->tx_overflow;
		const bp_stats_t *b = bp_stats(peer_of(p));
		bperr += b->rounds_err + b->bad_frames + b->rx_overflow;
	}
	return snprintf(buf, cap, "retx=%lu drop=%lu crc=%lu seqdrop=%lu spack=%lu segerr=%lu txovf=%lu bperr=%lu",
	                (unsigned long)retx, (unsigned long)drop, (unsigned long)crc, (unsigned long)seqd,
	                (unsigned long)spack, (unsigned long)segerr, (unsigned long)ovf, (unsigned long)bperr);
}
