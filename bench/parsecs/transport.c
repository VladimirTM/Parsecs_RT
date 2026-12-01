/* bench_transport over the PARSECS user API (PARSECS_Protocol_USER_Send /
 * PARSECS_Protocol_USER_Receive). Only glue: the stack is used as the demo
 * uses it, and nothing in PARSECS/ is called that the demo does not call.
 *
 * W1: GetRequest TypeID 0x01 with BER Null -> GetResponse Success with a BER
 *     Integer (the identity, 42/43/44), as in demo_task.c.
 * W2: CallRequest method 0xFE with the 997 B payload as one BER OctetString
 *     (1001 B of BER, WIT frame 1014 B = 4 x 250 + 14 B in 5 WIT PDUs) ->
 *     CallResponse Success with the echo, as in the segmentation test
 *     (feature/segmentation-test), with the bench payload instead of
 *     EncodeTestData.
 * A frame the stack accepts but whose operation, TypeID or BER content is not
 * the expected one is handed to the application with length 0, so it counts
 * as a corrupt delivery. A frame the stack itself rejects (USER_Receive error)
 * is dropped and counted in l7err, like any other loss.
 *
 * Bus holds (E4) go through PARSECS_Layer1_HoldLinesLow/ReleaseLines, the
 * demo's DEMO_BUS_HOLD_MS mechanism: a raw GPIO hold would be undone by the
 * Layer 1 bus recovery while the hold lasts. */

#include "bench_parsecs.h"

#include "bench_app.h"
#include "bench_config.h"
#include "bench_fault.h"
#include "bench_transport.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "PARSECS_Protocol_Interface.h"
#include "PARSECS_LowLevelAPI.h"
#include <ber.h>

#ifdef SPI_MASTER
#include "PARSECS_Layer1.h"
#else
#include "slave_identity.h"
#endif

/* main @ 584d904 (E1-HP, no hot-plug) has no PARSECS_HotPlug.h. */
#if defined(__has_include)
#if __has_include("PARSECS_HotPlug.h")
#define BENCH_PARSECS_HOTPLUG 1
#endif
#endif

#define W1_TYPE_ID    0x01U
#define W2_METHOD_ID  0xFEU
#define BER_MAX       PARSECS_WIT_FRAME_LENGTH

static uint8_t ber[BER_MAX];
static uint32_t l7err;      /* frames the stack refused to hand over (USER_Receive error) */
static uint32_t unexpected; /* frames accepted by the stack with an unexpected operation/TypeID */

static int map_send_status(int8_t st)
{
	if (st == PARSECS_PROTOCOL_OK)
	{
		return 0;
	}
	if (st == PARSECS_PROTOCOL_ERROR_BUSY || st == PARSECS_PROTOCOL_ERROR_BOARD_NOT_AVAILABLE)
	{
		return 1;   /* bench_app tries again next tick, until its own timeout */
	}
	return -1;
}

/* ============================================================ master ==== */
#ifdef SPI_MASTER

static const PARSECS_APP_BOARD_ADDRESS board_of[BENCH_MAX_SLAVES] = {
	CORE_TX_WIT_COMM_BOARD, CORE_TX_WIT_MOBILITY_BOARD, CORE_TX_WIT_PM_BOARD,
};

int bench_transport_send(uint8_t slave, const uint8_t *buf, uint16_t len)
{
	uint32_t ber_len = 0U;
	uint32_t packet_size = 0U;
	PARSECS_APP_OperationType op;
	uint8_t type;

	if (slave >= BENCH_MAX_SLAVES)
	{
		return -1;
	}
	if (len == 1U && buf[0] == BENCH_W1_REQUEST)
	{
		if (!BERNullDataEncode(ber, &ber_len))
		{
			return -1;
		}
		op = PARSECS_APP_GetRequest;
		type = W1_TYPE_ID;
	}
	else
	{
		if (len > BENCH_RESP_MAX || !BEROctetStringEncode((uint8_t *)buf, len, ber, &ber_len))
		{
			return -1;
		}
		op = PARSECS_APP_CallRequest;
		type = W2_METHOD_ID;
	}
	return map_send_status(PARSECS_Protocol_USER_Send(board_of[slave], CORE_TX_WIT_MOTHERBOARD,
	                                                  (uint8_t)board_of[slave], op, 0xFF, type, ber, ber_len,
	                                                  &packet_size));
}

int bench_transport_poll(uint8_t slave, uint8_t *buf, uint16_t cap, uint16_t *len)
{
	uint8_t src = 0U, dst = 0U, ctrl = 0U, type = 0U;
	PARSECS_APP_OperationType op = PARSECS_APP_GetRequest;
	uint32_t ber_len = 0U;
	int8_t st;

	if (slave >= BENCH_MAX_SLAVES)
	{
		return 0;
	}
	st = PARSECS_Protocol_USER_Receive(board_of[slave], &src, &dst, &op, &ctrl, &type, ber, sizeof ber, &ber_len);
	if (st == PARSECS_PROTOCOL_ERROR_NO_DATA || st == PARSECS_PROTOCOL_ERROR_BOARD_NOT_AVAILABLE)
	{
		return 0;
	}
	if (st != PARSECS_PROTOCOL_OK)
	{
		l7err++;
		return 0;
	}
	*len = 0U;
	if (src != (uint8_t)board_of[slave] || dst != CORE_TX_WIT_MOTHERBOARD || ctrl != PARSECS_APP_Success)
	{
		unexpected++;
		return 1;
	}
	if (op == PARSECS_APP_GetResponse && type == W1_TYPE_ID)
	{
		int8_t value = 0;
		uint32_t idx = 0U;
		if (cap >= 1U && BERIntegerDecode(&value, ber, &idx, ber_len) && idx == ber_len)
		{
			buf[0] = (uint8_t)value;
			*len = 1U;
		}
		return 1;
	}
	if (op == PARSECS_APP_CallResponse && type == W2_METHOD_ID)
	{
		uint32_t n = 0U, idx = 0U;
		if (BEROctetStringDecode(buf, &n, cap, ber, &idx, ber_len) && idx == ber_len)
		{
			*len = (uint16_t)n;
		}
		return 1;
	}
	unexpected++;
	return 1;
}

/* The application never retries; a request that timed out stays with the
 * stack (its ARQ/L4 state is not touched), and a late answer is logged by
 * bench_app as an L line. */
void bench_transport_abort(uint8_t slave)
{
	(void)slave;
}

int bench_transport_slave_poll(uint8_t *buf, uint16_t cap, uint16_t *len)
{
	(void)buf;
	(void)cap;
	(void)len;
	return 0;
}

int bench_transport_slave_reply(const uint8_t *buf, uint16_t len)
{
	(void)buf;
	(void)len;
	return -1;
}

/* ---- bus hold (E4) through Layer 1 ---- */
static bool hold_req, hold_on;

void bench_fault_port_bus_low(void)
{
	hold_req = true;
	hold_on = PARSECS_Layer1_HoldLinesLow();   /* false while a round is still on the bus */
}

void bench_fault_port_bus_release(void)
{
	if (!hold_req)
	{
		return;
	}
	/* HoldLinesLow forces the hold after TRANSACTION_TIMEOUT_TICKS calls, so
	 * this ends; normally the lines have been low since the next tick. */
	while (!hold_on)
	{
		hold_on = PARSECS_Layer1_HoldLinesLow();
	}
	PARSECS_Layer1_ReleaseLines();
	hold_req = false;
	hold_on = false;
}

/* ReleaseLines already restored I2C1 (i2c_restore). */
void bench_transport_bus_reinit(void)
{
}

static char link_char(uint8_t id)
{
	return (PARSECS_Get_Link_State(id) == PARSECS_LINK_UP) ? 'U' : 'D';
}

static char hp_char(uint8_t id)
{
#ifdef BENCH_PARSECS_HOTPLUG
	switch (PARSECS_Get_Slave_State(id))
	{
	case PARSECS_SLAVE_ABSENT:  return 'A';
	case PARSECS_SLAVE_LINKING: return 'L';
	case PARSECS_SLAVE_ACTIVE:  return 'V';
	default:                    return '?';
	}
#else
	(void)id;
	return '-';
#endif
}

/* slave_id of comm, mobility, pm = 0, 1, 2 (registration order in
 * PARSECS_Protocol_Interface_Task_Init, also on 584d904 for 0 and 1). */
int bench_transport_counters(char *out, size_t cap)
{
	uint32_t r[BENCH_MAX_SLAVES] = {0}, d[BENCH_MAX_SLAVES] = {0};
	char lk[BENCH_MAX_SLAVES + 1], hp[BENCH_MAX_SLAVES + 1];
	for (uint8_t i = 0U; i < BENCH_MAX_SLAVES; i++)
	{
		if (PARSECS_Get_ARQ_Stats(i, &r[i], &d[i]) != 0)
		{
			r[i] = d[i] = 0U;
			lk[i] = '-';
			hp[i] = '-';
			continue;
		}
		lk[i] = link_char(i);
		hp[i] = hp_char(i);
	}
	lk[BENCH_MAX_SLAVES] = hp[BENCH_MAX_SLAVES] = '\0';
	return snprintf(out, cap, "retx=%lu,%lu,%lu ldown=%lu,%lu,%lu link=%s hp=%s l7err=%lu unexp=%lu",
	                (unsigned long)r[0], (unsigned long)r[1], (unsigned long)r[2], (unsigned long)d[0],
	                (unsigned long)d[1], (unsigned long)d[2], lk, hp, (unsigned long)l7err, (unsigned long)unexpected);
}

void bench_parsecs_init(void)
{
	bench_app_init(BENCH_ROLE_MASTER, 0U);
}

void bench_parsecs_tick(void)
{
	if (hold_req && !hold_on)
	{
		hold_on = PARSECS_Layer1_HoldLinesLow();
	}
}

/* ============================================================= slave ==== */
#else

typedef enum { REQ_NONE = 0, REQ_W1, REQ_W2 } req_t;

static req_t last_req;           /* kind of the request handed to bench_app */
static bool reply_pending;       /* USER_Send was busy: retried every tick */
static req_t reply_kind;
static uint8_t reply_ber[BER_MAX];
static uint32_t reply_len;
static uint32_t busy_retries, ignored;
#ifdef BENCH_PARSECS_HOTPLUG
static uint32_t link_epoch;
#endif

static int8_t send_reply(req_t kind, const uint8_t *b, uint32_t n)
{
	uint32_t packet_size = 0U;
	return PARSECS_Protocol_USER_Send(CORE_TX_WIT_MOTHERBOARD, (uint8_t)PARSECS_SLAVE_BOARD, CORE_TX_WIT_MOTHERBOARD,
	                                  (kind == REQ_W1) ? PARSECS_APP_GetResponse : PARSECS_APP_CallResponse,
	                                  PARSECS_APP_Success, (kind == REQ_W1) ? W1_TYPE_ID : W2_METHOD_ID, b, n,
	                                  &packet_size);
}

int bench_transport_send(uint8_t slave, const uint8_t *buf, uint16_t len)
{
	(void)slave;
	(void)buf;
	(void)len;
	return -1;
}

int bench_transport_poll(uint8_t slave, uint8_t *buf, uint16_t cap, uint16_t *len)
{
	(void)slave;
	(void)buf;
	(void)cap;
	(void)len;
	return 0;
}

void bench_transport_abort(uint8_t slave)
{
	(void)slave;
}

int bench_transport_slave_poll(uint8_t *buf, uint16_t cap, uint16_t *len)
{
	uint8_t src = 0U, dst = 0U, ctrl = 0U, type = 0U;
	PARSECS_APP_OperationType op = PARSECS_APP_GetRequest;
	uint32_t ber_len = 0U;
	int8_t st;

	st = PARSECS_Protocol_USER_Receive(CORE_TX_WIT_MOTHERBOARD, &src, &dst, &op, &ctrl, &type, ber, sizeof ber,
	                                   &ber_len);
	if (st == PARSECS_PROTOCOL_ERROR_NO_DATA)
	{
		return 0;
	}
	if (st != PARSECS_PROTOCOL_OK)
	{
		l7err++;
		return 0;
	}
	if (src != CORE_TX_WIT_MOTHERBOARD || dst != (uint8_t)PARSECS_SLAVE_BOARD)
	{
		ignored++;
		return 0;
	}
	if (op == PARSECS_APP_GetRequest && type == W1_TYPE_ID)
	{
		last_req = REQ_W1;
		buf[0] = BENCH_W1_REQUEST;
		*len = 1U;
		return 1;
	}
	if (op == PARSECS_APP_CallRequest && type == W2_METHOD_ID)
	{
		uint32_t n = 0U, idx = 0U;
		last_req = REQ_W2;
		*len = 0U;   /* bench_app counts a bad payload in reqbad and still echoes it */
		if (BEROctetStringDecode(buf, &n, cap, ber, &idx, ber_len) && idx == ber_len)
		{
			*len = (uint16_t)n;
		}
		return 1;
	}
	unexpected++;
	return 0;
}

/* A busy stack (the previous response still being sent) keeps the reply and
 * sends it on a later tick, as the demo slave does. */
int bench_transport_slave_reply(const uint8_t *buf, uint16_t len)
{
	uint32_t n = 0U;
	int8_t st;

	if (last_req == REQ_W1)
	{
		if (len != 1U || !BERIntegerEncode((int8_t)buf[0], reply_ber, &n))
		{
			return -1;
		}
	}
	else if (last_req == REQ_W2)
	{
		if (!BEROctetStringEncode((uint8_t *)buf, len, reply_ber, &n))
		{
			return -1;
		}
	}
	else
	{
		return -1;
	}
	reply_kind = last_req;
	reply_len = n;
	last_req = REQ_NONE;
	st = send_reply(reply_kind, reply_ber, reply_len);
	if (st == PARSECS_PROTOCOL_ERROR_BUSY)
	{
		reply_pending = true;
		busy_retries++;
		return 0;
	}
	reply_pending = false;
	return map_send_status(st);
}

void bench_transport_bus_reinit(void)
{
}

int bench_transport_counters(char *out, size_t cap)
{
	uint32_t r = 0U, d = 0U;
	(void)PARSECS_Get_ARQ_Stats(0U, &r, &d);
	return snprintf(out, cap, "retx=%lu ldown=%lu link=%c l7err=%lu unexp=%lu ignored=%lu busy=%lu",
	                (unsigned long)r, (unsigned long)d, (PARSECS_Get_Link_State(0U) == PARSECS_LINK_UP) ? 'U' : 'D',
	                (unsigned long)l7err, (unsigned long)unexpected, (unsigned long)ignored,
	                (unsigned long)busy_retries);
}

void bench_parsecs_init(void)
{
#ifdef BENCH_PARSECS_HOTPLUG
	link_epoch = PARSECS_Get_Link_Epoch(0U);
#endif
	bench_app_init(BENCH_ROLE_SLAVE, (uint8_t)PARSECS_SLAVE_INDEX);
}

void bench_parsecs_tick(void)
{
#ifdef BENCH_PARSECS_HOTPLUG
	if (PARSECS_Get_Link_Epoch(0U) != link_epoch)
	{
		/* The master registered this board again: a reply still waiting
		 * belongs to the old link (the demo slave forgets it too). */
		link_epoch = PARSECS_Get_Link_Epoch(0U);
		reply_pending = false;
	}
#endif
	if (reply_pending && send_reply(reply_kind, reply_ber, reply_len) != PARSECS_PROTOCOL_ERROR_BUSY)
	{
		reply_pending = false;
	}
}

#endif
