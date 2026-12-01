#include "i2c_bytepipe.h"
#include "bench_fault.h"
#include "bench_port.h"

#include <string.h>

#define MASK (BP_RING_SIZE - 1U)

typedef struct
{
	uint8_t buf[BP_RING_SIZE];
	volatile uint32_t head;   /* written by the producer only */
	volatile uint32_t tail;   /* written by the consumer only */
} ring_t;

typedef struct
{
	ring_t tx, rx;
	bp_stats_t st;
	bool enabled;
} peer_t;

static bp_config_t cfg;
static const bp_ops_t *ops;
static peer_t peers[BP_MAX_PEERS];

/* master round */
static volatile bool round_active;
static volatile uint8_t round_peer;
static volatile uint8_t round_n;          /* TX data bytes in the current write */
static uint32_t round_start_ms;
static uint8_t next_peer;
static uint8_t wbuf[BP_K_MAX + 1U];
static uint8_t rbuf[BP_K_MAX + 1U];

/* slave */
typedef enum { SL_IDLE, SL_RX, SL_TX } sl_phase_t;
static volatile sl_phase_t sl_phase;
static volatile bool sl_listening, sl_rx_active;
static volatile uint8_t sl_tx_n;
static uint8_t sl_rbuf[BP_K_MAX + 1U];
static uint8_t sl_tbuf[BP_K_MAX + 1U];

static uint32_t ring_used(const ring_t *r) { return r->head - r->tail; }
static uint32_t ring_free(const ring_t *r) { return BP_RING_SIZE - ring_used(r); }

static uint32_t ring_peek(const ring_t *r, uint8_t *dst, uint32_t n)
{
	uint32_t used = ring_used(r);
	if (n > used) n = used;
	for (uint32_t i = 0U; i < n; i++)
	{
		dst[i] = r->buf[(r->tail + i) & MASK];
	}
	return n;
}

static void ring_push(peer_t *p, const uint8_t *src, uint32_t n)
{
	for (uint32_t i = 0U; i < n; i++)
	{
		if (ring_free(&p->rx) == 0U)
		{
			p->st.rx_overflow += n - i;
			return;
		}
		p->rx.buf[p->rx.head & MASK] = src[i];
		p->rx.head++;
		p->st.rx_bytes++;
	}
}

static void fault_bytes(uint8_t *data, uint32_t n)
{
	if (!cfg.fault_inject) return;
	for (uint32_t i = 0U; i < n; i++)
	{
		data[i] = bench_fault_tx_byte(data[i]);
	}
}

void bp_init(const bp_config_t *c, const bp_ops_t *o)
{
	cfg = *c;
	if (cfg.k == 0U || cfg.k > BP_K_MAX) cfg.k = BP_K_DEFAULT;
	if (cfg.n_peers > BP_MAX_PEERS) cfg.n_peers = BP_MAX_PEERS;
	if (!cfg.is_master) cfg.n_peers = 1U;
	ops = o;
	memset(peers, 0, sizeof peers);
	for (uint8_t i = 0U; i < cfg.n_peers; i++) peers[i].enabled = true;
	round_active = false;
	next_peer = 0U;
	sl_phase = SL_IDLE;
	sl_rx_active = false;
	sl_tx_n = 0U;
	sl_listening = false;
	if (!cfg.is_master)
	{
		sl_listening = (ops->slave_listen() == 0);
	}
}

void bp_set_k(uint8_t k)
{
	if (k >= 1U && k <= BP_K_MAX) cfg.k = k;
}

void bp_set_peer_enabled(uint8_t peer, bool enabled)
{
	if (peer < cfg.n_peers) peers[peer].enabled = enabled;
}

uint16_t bp_write(uint8_t peer, const uint8_t *data, uint16_t len)
{
	if (!cfg.is_master) peer = 0U;
	if (peer >= cfg.n_peers) return 0U;
	ring_t *r = &peers[peer].tx;
	uint32_t n = ring_free(r);
	if (n > len) n = len;
	for (uint32_t i = 0U; i < n; i++)
	{
		r->buf[(r->head + i) & MASK] = data[i];
	}
	r->head += n;
	return (uint16_t)n;
}

uint16_t bp_read(uint8_t peer, uint8_t *data, uint16_t cap)
{
	if (!cfg.is_master) peer = 0U;
	if (peer >= cfg.n_peers) return 0U;
	ring_t *r = &peers[peer].rx;
	uint32_t n = ring_peek(r, data, cap);
	r->tail += n;
	return (uint16_t)n;
}

uint16_t bp_tx_space(uint8_t peer)
{
	if (!cfg.is_master) peer = 0U;
	return (peer < cfg.n_peers) ? (uint16_t)ring_free(&peers[peer].tx) : 0U;
}

uint16_t bp_rx_avail(uint8_t peer)
{
	if (!cfg.is_master) peer = 0U;
	return (peer < cfg.n_peers) ? (uint16_t)ring_used(&peers[peer].rx) : 0U;
}

const bp_stats_t *bp_stats(uint8_t peer)
{
	return (peer < BP_MAX_PEERS) ? &peers[peer].st : &peers[0].st;
}

bool bp_is_master(void)
{
	return cfg.is_master;
}

bool bp_round_active(void)
{
	return round_active;
}

/* ------------------------------------------------------------- master ---- */

static void round_end(bool ok)
{
	peer_t *p = &peers[round_peer];
	if (ok) p->st.rounds_ok++;
	else p->st.rounds_err++;
	round_active = false;
}

void bp_master_tick(uint32_t now_ms)
{
	/* Bus hold (E4): SCL/SDA are GPIO outputs driven low. A round timeout
	 * here would abort and re-initialise I2C1, which puts the pins back on
	 * the I2C function and ends the hold early; so nothing starts and
	 * nothing is aborted until bench_fault_tick releases the lines. A round
	 * cut by the hold times out on the first tick after it. */
	if (bench_fault_hold_active())
	{
		return;
	}
	if (round_active)
	{
		if (now_ms - round_start_ms >= BP_ROUND_TIMEOUT_MS)
		{
			ops->master_abort();
			uint32_t key = bench_irq_lock();
			if (round_active)
			{
				peers[round_peer].st.timeouts++;
				round_end(false);
			}
			bench_irq_unlock(key);
		}
		return;
	}
	for (uint8_t i = 0U; i < cfg.n_peers; i++)
	{
		uint8_t pi = (uint8_t)((next_peer + i) % cfg.n_peers);
		if (!peers[pi].enabled) continue;
		next_peer = (uint8_t)((pi + 1U) % cfg.n_peers);
		peer_t *p = &peers[pi];
		uint8_t n = (uint8_t)ring_peek(&p->tx, &wbuf[1], cfg.k);
		wbuf[0] = n;
		fault_bytes(&wbuf[1], n);
		round_peer = pi;
		round_n = n;
		round_start_ms = now_ms;
		round_active = true;
		if (ops->master_write(cfg.peer_addr[pi], wbuf, (uint16_t)(n + 1U)) != 0)
		{
			uint32_t key = bench_irq_lock();
			if (round_active) round_end(false);
			bench_irq_unlock(key);
		}
		return;
	}
}

void bp_on_master_write_done(void)
{
	if (!round_active) return;
	peer_t *p = &peers[round_peer];
	p->tx.tail += round_n;            /* the slave has the bytes */
	p->st.tx_bytes += round_n;
	round_n = 0U;
	if (ops->master_read(cfg.peer_addr[round_peer], rbuf, (uint16_t)(cfg.k + 1U)) != 0)
	{
		round_end(false);
	}
}

void bp_on_master_read_done(void)
{
	if (!round_active) return;
	peer_t *p = &peers[round_peer];
	uint8_t m = rbuf[0];
	if (m > cfg.k)
	{
		p->st.bad_frames++;
		round_end(false);
		return;
	}
	ring_push(p, &rbuf[1], m);
	round_end(true);
}

void bp_on_master_error(int err)
{
	if (!round_active) return;
	/* An error before write_done consumes nothing: the same bytes go again. */
	if (err == BP_ERR_AF) peers[round_peer].st.nack_addr++;
	round_end(false);
}

/* -------------------------------------------------------------- slave ---- */

static void slave_take_rx(uint16_t got)
{
	peer_t *p = &peers[0];
	if (got == 0U) return;
	uint8_t n = sl_rbuf[0];
	if (n > cfg.k || got != (uint16_t)(n + 1U))
	{
		p->st.bad_frames++;
		return;
	}
	ring_push(p, &sl_rbuf[1], n);
}

static void slave_relisten(void)
{
	sl_phase = SL_IDLE;
	sl_listening = (ops->slave_listen() == 0);
}

void bp_on_slave_addr(bool master_writes)
{
	peer_t *p = &peers[0];
	if (master_writes)
	{
		sl_phase = SL_RX;
		sl_rx_active = true;
		if (ops->slave_rx_start(sl_rbuf, (uint16_t)(cfg.k + 1U)) != 0)
		{
			sl_rx_active = false;
			p->st.rounds_err++;
		}
		return;
	}
	/* repeated START for the read: close the write first */
	if (sl_rx_active)
	{
		uint16_t rem = ops->slave_rx_stop();
		sl_rx_active = false;
		slave_take_rx((uint16_t)(cfg.k + 1U - rem));
	}
	sl_phase = SL_TX;
	uint8_t n = (uint8_t)ring_peek(&p->tx, &sl_tbuf[1], cfg.k);
	sl_tbuf[0] = n;
	fault_bytes(&sl_tbuf[1], n);
	memset(&sl_tbuf[1 + n], 0, (size_t)(cfg.k - n));
	sl_tx_n = n;
	if (ops->slave_tx_start(sl_tbuf, (uint16_t)(cfg.k + 1U)) != 0)
	{
		sl_tx_n = 0U;
		p->st.rounds_err++;
	}
}

void bp_on_slave_rx_done(void)
{
	if (!sl_rx_active) return;
	sl_rx_active = false;
	slave_take_rx((uint16_t)(cfg.k + 1U));
}

/* NACK of the last read byte (I2C_Slave_AF) or STOP. */
void bp_on_slave_listen_done(void)
{
	peer_t *p = &peers[0];
	if (sl_rx_active)
	{
		uint16_t rem = ops->slave_rx_stop();
		sl_rx_active = false;
		slave_take_rx((uint16_t)(cfg.k + 1U - rem));
	}
	if (sl_phase == SL_TX)
	{
		if (sl_tx_n != 0U && ops->slave_tx_remaining() == 0U)
		{
			p->tx.tail += sl_tx_n;
			p->st.tx_bytes += sl_tx_n;
		}
		sl_tx_n = 0U;
		p->st.rounds_ok++;
	}
	slave_relisten();
}

void bp_on_slave_error(int err)
{
	peer_t *p = &peers[0];
	(void)err;
	if (sl_rx_active)
	{
		(void)ops->slave_rx_stop();
		sl_rx_active = false;
	}
	sl_tx_n = 0U;
	p->st.rounds_err++;
	sl_listening = false;
}

void bp_slave_tick(uint32_t now_ms)
{
	(void)now_ms;
	if (!sl_listening)
	{
		uint32_t key = bench_irq_lock();
		slave_relisten();
		bench_irq_unlock(key);
	}
}
