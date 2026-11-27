#ifndef I2C_BYTEPIPE_H
#define I2C_BYTEPIPE_H

/* Byte channel over I2C1 for the stream stacks (MIN, tinyproto) and the
 * polling ablation of libcsp (plan 2, 8, E8).
 *
 * Master: round-robin, at most one round per 1 ms tick, one peer per round:
 *   write [n][n bytes, n <= K]  +  Sr  +  read [m][K bytes, m <= K valid]
 * through DMA; a round that has not finished after BP_ROUND_TIMEOUT_MS is
 * aborted. K is configurable (32 by default, 1 for E8a, max BP_K_MAX).
 * Slave: I2C1 permanently in listen; the write lands in a DMA buffer, the
 * read is served from a ring buffer.
 *
 * Nothing is lost or duplicated by a failed round: the master consumes its
 * TX bytes only when the write completed, and the slave only when the master
 * read the whole frame (DMA counter 0 when the master NACKs the last byte).
 * The bytes on the wire are not protected here; integrity is the job of the
 * stack above (MIN CRC32, tinyproto FCS).
 *
 * The core (this file + i2c_bytepipe.c) has no HAL dependency; the HAL glue
 * is i2c_bytepipe_stm32.c (target only, defines the HAL I2C callbacks, so it
 * must not be linked together with PARSECS_Layer1.c). */

#include <stdbool.h>
#include <stdint.h>

#define BP_K_MAX             32U
#define BP_K_DEFAULT         32U
#define BP_MAX_PEERS         3U
#define BP_RING_SIZE         1024U   /* per direction per peer, power of two */
#define BP_ROUND_TIMEOUT_MS  5U

typedef struct
{
	/* master */
	int (*master_write)(uint8_t addr7, const uint8_t *buf, uint16_t len);  /* FIRST_FRAME, no STOP */
	int (*master_read)(uint8_t addr7, uint8_t *buf, uint16_t len);         /* Sr + read, LAST_FRAME */
	void (*master_abort)(void);
	/* slave */
	int (*slave_listen)(void);
	int (*slave_rx_start)(uint8_t *buf, uint16_t len);
	uint16_t (*slave_rx_stop)(void);         /* stops RX DMA, returns bytes not received */
	int (*slave_tx_start)(const uint8_t *buf, uint16_t len);
	uint16_t (*slave_tx_remaining)(void);    /* DMA counter of the current TX */
} bp_ops_t;

typedef struct
{
	bool is_master;
	uint8_t k;                     /* bytes per round per direction, 1..BP_K_MAX */
	uint8_t n_peers;               /* master: number of peers */
	uint8_t peer_addr[BP_MAX_PEERS];
	bool fault_inject;             /* call bench_fault_tx_byte on data bytes */
} bp_config_t;

typedef struct
{
	uint32_t rounds_ok;
	uint32_t rounds_err;
	uint32_t nack_addr;      /* master: address not acknowledged (peer absent) */
	uint32_t timeouts;
	uint32_t bad_frames;     /* length byte inconsistent with the bytes received */
	uint32_t rx_overflow;    /* bytes dropped because the RX ring was full */
	uint32_t tx_bytes;
	uint32_t rx_bytes;
} bp_stats_t;

enum
{
	BP_ERR_NONE = 0,
	BP_ERR_AF = 1,          /* NACK */
	BP_ERR_OTHER = 2,       /* BERR, ARLO, OVR, DMA, timeout */
};

void bp_init(const bp_config_t *cfg, const bp_ops_t *ops);
void bp_set_k(uint8_t k);
void bp_set_peer_enabled(uint8_t peer, bool enabled);

/* Stack side (task context). Slave: peer is ignored (0). */
uint16_t bp_write(uint8_t peer, const uint8_t *data, uint16_t len);
uint16_t bp_read(uint8_t peer, uint8_t *data, uint16_t cap);
uint16_t bp_tx_space(uint8_t peer);
uint16_t bp_rx_avail(uint8_t peer);

/* Task context, once per 1 ms tick. */
void bp_master_tick(uint32_t now_ms);
void bp_slave_tick(uint32_t now_ms);

/* Events from the HAL glue (ISR context). */
void bp_on_master_write_done(void);
void bp_on_master_read_done(void);
void bp_on_master_error(int err);
void bp_on_slave_addr(bool master_writes);
void bp_on_slave_rx_done(void);
void bp_on_slave_listen_done(void);
void bp_on_slave_error(int err);

const bp_stats_t *bp_stats(uint8_t peer);
bool bp_round_active(void);
bool bp_is_master(void);

#endif
