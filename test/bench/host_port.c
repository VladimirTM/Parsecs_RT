#include "bench_host_port.h"

#include <stdio.h>
#include <string.h>

uint32_t bench_host_cyc;
uint32_t bench_host_ms;
uint8_t bench_host_gpio[16];
bool bench_host_nrst;
uint32_t bench_host_resets;
uint32_t bench_host_uid[3] = {0x00360041U, 0x3438510FU, 0x33383731U};

char host_log[1 << 22];
size_t host_log_len;
FILE *host_log_file;

void bench_host_log(const char *line)
{
	size_t n = strlen(line);
	if (host_log_len + n < sizeof host_log)
	{
		memcpy(host_log + host_log_len, line, n);
		host_log_len += n;
		host_log[host_log_len] = '\0';
	}
	if (host_log_file != NULL)
	{
		fputs(line, host_log_file);
	}
}
