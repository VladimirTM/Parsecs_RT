#ifndef BENCH_PORT_H
#define BENCH_PORT_H

/* Everything target-specific used by bench/common. The host tests provide
 * bench_host_port.h (test/bench/stubs) with the same names. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef BENCH_HOST
#include "bench_host_port.h"
#else
#include "stm32f4xx.h"
#include "FreeRTOS.h"
#include "task.h"
#include "log.h"   /* LOG_SERIAL: same non-blocking USB path for every stack */

#define BENCH_CYCCNT()        (DWT->CYCCNT)
#define BENCH_CPU_HZ          168000000UL
#define BENCH_GPIO_SET(pin)   (GPIOE->BSRR = (1UL << (pin)))
#define BENCH_GPIO_CLR(pin)   (GPIOE->BSRR = (1UL << ((pin) + 16U)))
#define BENCH_LOG_LINE(s)     LOG_SERIAL("%s", (s))

static inline uint32_t bench_port_ms(void) { return (uint32_t)xTaskGetTickCount(); }
static inline uint32_t bench_irq_lock(void) { uint32_t k = __get_PRIMASK(); __disable_irq(); return k; }
static inline void bench_irq_unlock(uint32_t k) { __set_PRIMASK(k); }
static inline void bench_port_system_reset(void) { NVIC_SystemReset(); }
#endif

#endif
