#ifndef BENCH_TRANSPORT_H
#define BENCH_TRANSPORT_H

/* Abstract transport, implemented once per stack in bench/<stack>/transport.c
 * (PARSECS: over PARSECS_Protocol_USER_Send/Receive). bench_app calls only
 * these functions. Slave indices: 0 comm (0x08), 1 mobility (0x09), 2 pm (0x0A). */

#include <stddef.h>
#include <stdint.h>

typedef enum
{
	BENCH_ROLE_MASTER = 0,
	BENCH_ROLE_SLAVE = 1,
} bench_role_t;

/* Master. send: 0 = accepted, >0 = busy (bench_app retries the same request
 * on the next tick until its timeout), <0 = error (sample status SEND_ERR).
 * poll: 1 = a complete response for that slave was copied into buf. */
int bench_transport_send(uint8_t slave, const uint8_t *buf, uint16_t len);
int bench_transport_poll(uint8_t slave, uint8_t *buf, uint16_t cap, uint16_t *len);
/* Called after an application timeout; the adapter may drop pending state
 * (optional, may be empty). The application itself never retries. */
void bench_transport_abort(uint8_t slave);

/* Slave. poll: 1 = a complete request was copied into buf. reply: as send. */
int bench_transport_slave_poll(uint8_t *buf, uint16_t cap, uint16_t *len);
int bench_transport_slave_reply(const uint8_t *buf, uint16_t len);

/* Both roles. */
void bench_transport_bus_reinit(void);                 /* after a bus hold */
int bench_transport_counters(char *buf, size_t cap);   /* "retx=.. nack=.. drop=.." */

#endif
