#ifndef BENCH_HOST_PORT_H
#define BENCH_HOST_PORT_H

/* Host replacements for bench_port.h: a settable cycle counter and ms tick,
 * a GPIO state array and a log that is captured in memory and optionally
 * echoed to a file. */

#include <stdbool.h>
#include <stdint.h>

extern uint32_t bench_host_cyc;
extern uint32_t bench_host_ms;
extern uint8_t bench_host_gpio[16];
extern bool bench_host_nrst;
extern uint32_t bench_host_uid[3];
void bench_host_log(const char *line);

#define BENCH_CYCCNT()        (bench_host_cyc)
#define BENCH_CPU_HZ          168000000UL
#define BENCH_GPIO_SET(pin)   (bench_host_gpio[(pin)] = 1U)
#define BENCH_GPIO_CLR(pin)   (bench_host_gpio[(pin)] = 0U)
#define BENCH_LOG_LINE(s)     bench_host_log(s)

static inline uint32_t bench_port_ms(void) { return bench_host_ms; }
static inline uint32_t bench_irq_lock(void) { return 0U; }
static inline void bench_irq_unlock(uint32_t k) { (void)k; }
extern uint32_t bench_host_resets;
static inline void bench_port_system_reset(void) { bench_host_resets++; }

#endif
