/* MIN adapter of the bench (plan phase 4). Internal interface between the
 * files of bench/min; the firmware projects call only bmin_init and the two
 * tick functions.
 *
 * Layers (one FreeRTOS task, myTestTask, as for PARSECS, plan 3.1):
 *   bench_app  <->  transport.c (segmentation, bench_transport_*)
 *              <->  MIN (third_party/min, one min.c instance per port)
 *              <->  i2c/min_chan.c (MIN callbacks over i2c_bytepipe)
 *              <->  i2c_bytepipe + HAL glue (bench/common)
 * Ports: master port i = slave index i (0 comm, 1 mobility, 2 pm) = byte
 * pipe peer i; slave: port 0. */
#ifndef BMIN_H
#define BMIN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifndef BMIN_CONFIG_H
#error "compile with -include bench/min/config/<C0|C1|C1K1>.h (the same for min.c: struct min_context depends on it)"
#endif

#include "min.h"
#include "i2c_bytepipe.h"
#include "bench_transport.h"

#ifndef BMIN_N_INST
#define BMIN_N_INST 3     /* min.c instances linked: 3 on the master, 1 on a slave */
#endif

#define BMIN_ID          0x01U   /* MIN identifier of every bench frame */
#define BMIN_SEG_HDR     2U      /* msg_no, index | 0x80 on the last segment */
#define BMIN_SEG_PAYLOAD 250U    /* MIN payload of a full segment (PARSECS WIT PDU) */
#define BMIN_SEG_DATA    (BMIN_SEG_PAYLOAD - BMIN_SEG_HDR)
#define BMIN_MSG_HDR     3U      /* length (2 B, little endian), reserved */
#define BMIN_MSG_MAX     1024U   /* = BENCH_RESP_MAX */
#define BMIN_SEG_MAX     ((BMIN_MSG_HDR + BMIN_MSG_MAX + BMIN_SEG_DATA - 1U) / BMIN_SEG_DATA)
#define BMIN_PEER_IDLE_MS 5000U  /* master: stop polling a slave the application left */
/* master: rounds to a slave, after it is (re)enabled, before the first new
 * request goes out: enough to bring in a RESET frame (11 B) the slave queued
 * at boot, so it never crosses our first request (see transport.c). */
#define BMIN_SETTLE_ROUNDS ((16U + BMIN_BP_K - 1U) / BMIN_BP_K + 1U)

#if MAX_PAYLOAD < BMIN_SEG_PAYLOAD
#error "MAX_PAYLOAD must hold one segment (250 B)"
#endif

/* One min.c instance (renamed functions, see min_inst_rename.h). */
typedef struct
{
	void (*init)(struct min_context *self, uint8_t port);
	bool (*queue)(struct min_context *self, uint8_t min_id, uint8_t const *payload, uint8_t len);
	void (*poll)(struct min_context *self, uint8_t const *buf, uint32_t len);
	void (*reset)(struct min_context *self, bool inform_other_side);
} bmin_inst_t;
extern const bmin_inst_t bmin_inst[BMIN_N_INST];

/* Counters, per port. */
typedef struct
{
	uint32_t tx_frames;     /* transport data frames put on the channel */
	uint32_t retx;          /* of which retransmissions (SEQ already sent) */
	uint32_t acks;          /* ACK frames sent */
	uint32_t tx_overflow;   /* bytes the byte channel refused (frame cut short) */
	uint32_t crc_fail;      /* frames dropped by MIN on CRC (MIN debug hook) */
	uint32_t eof_fail;      /* frames dropped on a bad EOF byte */
	uint32_t len_drop;      /* frames dropped as longer than MAX_PAYLOAD */
	uint32_t seg_err;       /* segments out of sequence / bad message length */
	uint32_t rx_drop;       /* complete messages dropped: receive queue full */
	uint32_t tx_drop;       /* slave: reply replaced before MIN took it */
	uint32_t other_id;      /* frames with an identifier other than BMIN_ID */
} bmin_stats_t;

/* min_chan.c */
void bmin_chan_init(void);
void bmin_chan_reset_seen(uint8_t port);   /* after a MIN transport reset */

/* port/min_port.c: counts MIN's own diagnostic messages per port. */
void bmin_port_set_current(uint8_t port);

/* transport.c */
void bmin_init(bench_role_t role, uint8_t self_index, const bp_ops_t *ops);
void bmin_protocol_tick(void);    /* min_poll on every port: RX of the last rounds, timers, TX */
void bmin_link_tick(void);        /* one i2c_bytepipe round (master) / listen upkeep (slave) */
bmin_stats_t *bmin_stats(uint8_t port);
struct min_context *bmin_ctx(uint8_t port);
uint8_t bmin_n_ports(void);
bool bmin_is_master(void);

/* i2c/min_i2c_stm32.c (target): HAL glue of the byte channel. */
const bp_ops_t *bmin_bus_ops(void);

/* Pure helpers (host-tested). */
uint8_t bmin_segment(const uint8_t *msg, uint16_t len, uint8_t msg_no,
                     uint8_t seg[BMIN_SEG_MAX][BMIN_SEG_PAYLOAD], uint8_t seg_len[BMIN_SEG_MAX]);

#endif
