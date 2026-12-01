/* MIN callbacks over the byte channel of bench/common (i2c_bytepipe).
 * No HAL here (host-tested); the HAL glue is i2c_bytepipe_stm32.c, and
 * bench_fault_tx_byte is applied by i2c_bytepipe on every data byte of a
 * round (plan 3.5), so MIN's bytes are corrupted right before the wire.
 *
 * MIN does not count retransmissions, so the TX byte stream is inspected
 * here: after min_tx_start, bytes 0-2 are the raw header (AA AA AA), byte 3
 * the id/control byte and byte 4 the SEQ of a transport frame (no stuff
 * byte can come before them). A data frame whose SEQ is not the next new
 * SEQ was sent before: a retransmission. */
#include "bmin.h"
#include "bench_probe.h"

/* Worst case of stuff bytes in a frame of MAX_PAYLOAD (one after every two
 * 0xAA). min_tx_space() is compared by MIN with the size without stuffing
 * (ON_WIRE_SIZE), so it is reported this much lower: a frame MIN starts is
 * never cut by a full channel (still counted in tx_overflow if it were). */
#define BMIN_STUFF_MARGIN ((MAX_PAYLOAD + 8U) / 2U)

#define BMIN_MAX_PORTS 3U

typedef struct
{
	uint16_t idx;        /* byte index in the current frame */
	uint8_t id;          /* id/control of the current frame */
	uint8_t next_seq;    /* next SEQ that would be a new frame */
	uint32_t resets;     /* MIN resets_received last seen */
} tx_track_t;

static tx_track_t trk[BMIN_MAX_PORTS];

void bmin_chan_init(void)
{
	for (uint8_t i = 0U; i < BMIN_MAX_PORTS; i++)
	{
		trk[i].idx = 0U;
		trk[i].id = 0U;
		trk[i].next_seq = 0U;
		trk[i].resets = 0U;
	}
}

void bmin_chan_reset_seen(uint8_t port)
{
	if (port < BMIN_MAX_PORTS) trk[port].next_seq = 0U;
}

static uint8_t bp_peer(uint8_t port)
{
	return bmin_is_master() ? port : 0U;
}

uint16_t min_tx_space(uint8_t port)
{
	uint16_t f = bp_tx_space(bp_peer(port));
	return (f > BMIN_STUFF_MARGIN) ? (uint16_t)(f - BMIN_STUFF_MARGIN) : 0U;
}

void min_tx_start(uint8_t port)
{
	if (port >= BMIN_MAX_PORTS) return;
	trk[port].idx = 0U;
	/* a RESET from the peer restarts our SEQ at 0 (transport_fifo_reset) */
	struct min_context *c = bmin_ctx(port);
	if (c != NULL && c->transport_fifo.resets_received != trk[port].resets)
	{
		trk[port].resets = c->transport_fifo.resets_received;
		trk[port].next_seq = 0U;
	}
}

void min_tx_byte(uint8_t port, uint8_t byte)
{
	if (port >= BMIN_MAX_PORTS) return;
	bmin_stats_t *s = bmin_stats(port);
	if (bp_write(bp_peer(port), &byte, 1U) != 1U) s->tx_overflow++;

	tx_track_t *t = &trk[port];
	if (t->idx == 3U)
	{
		t->id = byte;
		if (byte == 0xFFU) s->acks++;
	}
	else if (t->idx == 4U && (t->id & 0x80U) != 0U && t->id != 0xFFU && t->id != 0xFEU)
	{
		s->tx_frames++;
		if (byte == t->next_seq) t->next_seq++;
		else s->retx++;
	}
	if (t->idx != 0xFFFFU) t->idx++;
}

void min_tx_finished(uint8_t port)
{
	(void)port;
}
