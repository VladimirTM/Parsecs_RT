/* C1: the budgets of PARSECS where MIN has a setting (plan 3.4).
 *   MTU 250 B (PARSECS WIT PDU), frame retransmission 140 ms (= PARSECS
 *   ARQ_RTO_ROUNDS 70 rounds x 2 ms with 2 slaves), peer considered gone
 *   after 1500 ms (~ PARSECS LINK_DOWN, 1.5 s). The periodic ACK keeps the
 *   authors' ratio (half the frame timeout). Window and FIFO stay as in C0. */
#ifndef BMIN_CONFIG_H
#define BMIN_CONFIG_H

#define MAX_PAYLOAD                           (250U)
#define TRANSPORT_FRAME_RETRANSMIT_TIMEOUT_MS (140U)
#define TRANSPORT_ACK_RETRANSMIT_TIMEOUT_MS   (70U)
#define TRANSPORT_IDLE_TIMEOUT_MS             (1500U)

#define BMIN_BP_K 32U

#endif
