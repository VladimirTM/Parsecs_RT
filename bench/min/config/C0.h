/* C0: the values of the MIN authors (plan 3.4). Nothing from min.h/min.c is
 * overridden, so MIN keeps (min.c @ 40315e7):
 *   MAX_PAYLOAD 255, FIFO 16 frames / 1024 B of payload,
 *   TRANSPORT_MAX_WINDOW_SIZE 16,
 *   TRANSPORT_FRAME_RETRANSMIT_TIMEOUT_MS 50, TRANSPORT_ACK_RETRANSMIT_TIMEOUT_MS 25,
 *   TRANSPORT_IDLE_TIMEOUT_MS 1000 (no retransmission while the peer is silent).
 * Only the byte channel below MIN is set here. */
#ifndef BMIN_CONFIG_H
#define BMIN_CONFIG_H

#define BMIN_BP_K 32U   /* i2c_bytepipe bytes per round per direction (default of bench/common) */

#endif
