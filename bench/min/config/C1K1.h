/* E8a (plan RQ7): C1 over a byte channel limited to 1 B per round per
 * direction, i.e. the bus schedule of PARSECS (1 B / round / ms). C1 rather
 * than C0, so the frame timeout (140 ms) is not shorter than one W1 exchange
 * at 1 B/round (~70 ms with 2 slaves), which would add spurious
 * retransmissions to the ablation. */
#ifndef BMIN_CONFIG_H
#define BMIN_CONFIG_H

#define MAX_PAYLOAD                           (250U)
#define TRANSPORT_FRAME_RETRANSMIT_TIMEOUT_MS (140U)
#define TRANSPORT_ACK_RETRANSMIT_TIMEOUT_MS   (70U)
#define TRANSPORT_IDLE_TIMEOUT_MS             (1500U)

#define BMIN_BP_K 1U

#endif
