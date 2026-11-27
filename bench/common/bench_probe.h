#ifndef BENCH_PROBE_H
#define BENCH_PROBE_H

/* GPIO probes for the logic analyser (plan section 3.3.2). One BSRR store
 * per edge. Without -DBENCH every macro is empty, so a build without -DBENCH
 * is identical to the uninstrumented code. */

#include "bench_config.h"

#if defined(BENCH)
#include "bench_port.h"
#define BENCH_PROBE_HI(pin)        BENCH_GPIO_SET(pin)
#define BENCH_PROBE_LO(pin)        BENCH_GPIO_CLR(pin)
#define BENCH_PROBE(pin, level)    do { if (level) { BENCH_GPIO_SET(pin); } else { BENCH_GPIO_CLR(pin); } } while (0)
void bench_probe_init(bool is_master);
#else
#define BENCH_PROBE_HI(pin)        ((void)0)
#define BENCH_PROBE_LO(pin)        ((void)0)
#define BENCH_PROBE(pin, level)    ((void)0)
#define bench_probe_init(m)        ((void)0)
#endif

#endif
