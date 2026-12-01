/* Table of the min.c instances linked into this firmware (one per port). */
#include "bmin.h"

#define BMIN_DECL(p)                                                                  \
	void p##min_init_context(struct min_context *self, uint8_t port);                 \
	bool p##min_queue_frame(struct min_context *self, uint8_t min_id,                 \
	                        uint8_t const *payload, uint8_t payload_len);             \
	void p##min_poll(struct min_context *self, uint8_t const *buf, uint32_t buf_len);  \
	void p##min_transport_reset(struct min_context *self, bool inform_other_side);
#define BMIN_ENTRY(p) {p##min_init_context, p##min_queue_frame, p##min_poll, p##min_transport_reset}

BMIN_DECL(p0_)
#if BMIN_N_INST >= 2
BMIN_DECL(p1_)
#endif
#if BMIN_N_INST >= 3
BMIN_DECL(p2_)
#endif

const bmin_inst_t bmin_inst[BMIN_N_INST] = {
	BMIN_ENTRY(p0_),
#if BMIN_N_INST >= 2
	BMIN_ENTRY(p1_),
#endif
#if BMIN_N_INST >= 3
	BMIN_ENTRY(p2_),
#endif
};
