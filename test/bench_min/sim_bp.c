/* Fake i2c_bytepipe for one node (compiled once per node with -DNODE and
 * -DSIM_NODE: 0 master, 1 comm, 2 mobility). Bytes move in sim_round(). */
#include "i2c_bytepipe.h"
#include "sim.h"

#include <string.h>

static bool is_master;
static bp_stats_t st[BP_MAX_PEERS];

void bp_init(const bp_config_t *cfg, const bp_ops_t *ops)
{
	(void)ops;
	is_master = cfg->is_master;
	if (is_master)
	{
		for (uint8_t i = 0U; i < 3U; i++) sim.peer_en[i] = (i < cfg->n_peers);
		sim.k = cfg->k;
	}
	memset(st, 0, sizeof st);
}

void bp_set_k(uint8_t k) { sim.k = k; }

void bp_set_peer_enabled(uint8_t peer, bool en)
{
	if (is_master && peer < 3U) sim.peer_en[peer] = en;
}

static sim_fifo_t *txf(uint8_t peer) { return is_master ? &sim.m_tx[peer] : &sim.s_tx[SIM_NODE - 1]; }
static sim_fifo_t *rxf(uint8_t peer) { return is_master ? &sim.m_rx[peer] : &sim.s_rx[SIM_NODE - 1]; }

uint16_t bp_write(uint8_t peer, const uint8_t *data, uint16_t len) { return sim_push(txf(peer), data, len, SIM_RING); }
uint16_t bp_read(uint8_t peer, uint8_t *data, uint16_t cap) { return sim_pop(rxf(peer), data, cap); }
uint16_t bp_tx_space(uint8_t peer) { return (uint16_t)(SIM_RING - sim_used(txf(peer))); }
uint16_t bp_rx_avail(uint8_t peer) { return (uint16_t)sim_used(rxf(peer)); }

void bp_master_tick(uint32_t now_ms) { (void)now_ms; sim_round(); }
void bp_slave_tick(uint32_t now_ms) { (void)now_ms; }

const bp_stats_t *bp_stats(uint8_t peer)
{
	peer = (peer < BP_MAX_PEERS) ? peer : 0U;
	if (is_master) st[peer].rounds_ok = sim.rounds_ok[peer];
	return &st[peer];
}
bool bp_is_master(void) { return is_master; }
bool bp_round_active(void) { return false; }
