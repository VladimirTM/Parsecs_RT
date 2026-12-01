/* Simulated I2C byte channel shared by the nodes of test_min.c (not renamed). */
#ifndef SIM_H
#define SIM_H
#include <stdbool.h>
#include <stdint.h>

#define SIM_SLAVES  2U
#define SIM_RING    1024U    /* = BP_RING_SIZE */
#define SIM_FIFO    8192U

typedef struct
{
	uint8_t buf[SIM_FIFO];
	uint32_t h, t;
} sim_fifo_t;

typedef struct
{
	sim_fifo_t m_tx[3], m_rx[3];     /* master side, per peer */
	sim_fifo_t s_tx[SIM_SLAVES], s_rx[SIM_SLAVES];
	bool peer_en[3];
	uint8_t next_peer;
	uint8_t k;
	uint32_t rounds[3];
	uint32_t rounds_ok[3];   /* rounds that reached the slave (bytes may still be lost) */
} sim_t;

extern sim_t sim;
uint32_t sim_used(const sim_fifo_t *f);
uint16_t sim_push(sim_fifo_t *f, const uint8_t *d, uint16_t n, uint32_t cap);
uint16_t sim_pop(sim_fifo_t *f, uint8_t *d, uint16_t cap);
void sim_round(void);   /* one master round (called from the master's bp_master_tick) */

#endif
