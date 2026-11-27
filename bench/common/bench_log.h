#ifndef BENCH_LOG_H
#define BENCH_LOG_H

/* Bench log lines: "@<line> <TYPE> <fields>\n". The line number counts every
 * bench line since boot, so a line dropped by the USB log ring shows up as a
 * gap (checked by tools/bench/validate_run.py). Format of each TYPE:
 * bench/README.md, section "Log format". */

#include <stddef.h>
#include <stdint.h>

void bench_logf(const char *fmt, ...);
uint32_t bench_log_lines(void);
/* Decimal text of a 64-bit value (newlib-nano printf has no %llu). */
const char *bench_u64(char *buf, uint64_t v);

#endif
