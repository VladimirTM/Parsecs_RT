/* Build glue, not a change of MIN: third_party/min/target/min.c is compiled
 * once per port with -DMIN_INST=p<i>_ -include min_inst_rename.h, so every
 * port gets its own copy of the global payloads_ring_buffer.
 *
 * Why: in min.c @ 40315e7 the payload ring of the transport FIFO is one
 * global array shared by every min_context, while each context keeps its
 * own offsets into it. Two contexts on the master (comm and mobility) would
 * overwrite each other's queued payloads, and the CRC is computed when the
 * frame is sent, over the overwritten bytes, so the receiver accepts them.
 * test/bench_min shows the corruption with one shared copy.
 *
 * The callbacks (min_tx_byte, min_time_ms, ...) are not renamed: one set
 * serves every port through the port argument. */
#ifndef MIN_INST_RENAME_H
#define MIN_INST_RENAME_H

#ifndef MIN_INST
#error "MIN_INST (p0_, p1_, p2_) must be defined"
#endif

#define BMIN_CAT2(a, b) a##b
#define BMIN_CAT(a, b) BMIN_CAT2(a, b)

#define payloads_ring_buffer          BMIN_CAT(MIN_INST, payloads_ring_buffer)
#define min_queue_frame               BMIN_CAT(MIN_INST, min_queue_frame)
#define min_queue_has_space_for_frame BMIN_CAT(MIN_INST, min_queue_has_space_for_frame)
#define min_send_frame                BMIN_CAT(MIN_INST, min_send_frame)
#define min_poll                      BMIN_CAT(MIN_INST, min_poll)
#define min_transport_reset           BMIN_CAT(MIN_INST, min_transport_reset)
#define min_init_context              BMIN_CAT(MIN_INST, min_init_context)

#endif
