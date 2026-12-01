/* OS side of MIN: time from the FreeRTOS tick (the same 1 ms tick for every
 * stack) and the diagnostic hook.
 *
 * MIN keeps no counter for frames it drops on CRC, EOF or length; it only
 * calls min_debug_print() when compiled with MIN_DEBUG_PRINTING (an option
 * of the authors, same behaviour). The firmware compiles min.c with it and
 * this hook counts those three messages by their constant prefix, without
 * formatting anything (cost: one call and a first-character compare per
 * MIN debug message). */
#include "bmin.h"
#include "bench_port.h"

#include <string.h>

static uint8_t cur_port;

void bmin_port_set_current(uint8_t port)
{
	cur_port = port;
}

uint32_t min_time_ms(void)
{
	return bench_port_ms();
}

static bool starts(const char *s, const char *p)
{
	return strncmp(s, p, strlen(p)) == 0;
}

#ifdef MIN_DEBUG_PRINTING
void min_debug_print(const char *msg, ...)
{
	if (msg == NULL) return;
	char c = msg[0];
	if (c != 'C' && c != 'R' && c != 'D') return;
	bmin_stats_t *s = bmin_stats(cur_port);
	if (s == NULL) return;
	if (starts(msg, "Checksum failed")) s->crc_fail++;
	else if (starts(msg, "Received invalid EOF")) s->eof_fail++;
	else if (starts(msg, "Dropping frame because length")) s->len_drop++;
}
#endif
