#include "bench_log.h"
#include "bench_port.h"

#include <stdarg.h>
#include <stdio.h>

static uint32_t line_no;

void bench_logf(const char *fmt, ...)
{
	char buf[200];
	int n = snprintf(buf, sizeof buf, "@%lu ", (unsigned long)line_no);
	va_list ap;
	va_start(ap, fmt);
	if (n > 0 && (size_t)n < sizeof buf)
	{
		(void)vsnprintf(buf + n, sizeof buf - (size_t)n, fmt, ap);
	}
	va_end(ap);
	line_no++;
	BENCH_LOG_LINE(buf);
}

uint32_t bench_log_lines(void)
{
	return line_no;
}

const char *bench_u64(char *buf, uint64_t v)
{
	char tmp[21];
	int i = 0;
	do
	{
		tmp[i++] = (char)('0' + (int)(v % 10U));
		v /= 10U;
	} while (v != 0U);
	for (int j = 0; j < i; j++)
	{
		buf[j] = tmp[i - 1 - j];
	}
	buf[i] = '\0';
	return buf;
}
