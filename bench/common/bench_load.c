#include "bench_load.h"
#include "bench_config.h"
#include "bench_port.h"
#include "bench_probe.h"
#include "bench_time.h"

static volatile uint8_t load_pct;
static volatile uint32_t busy_cyc;

uint32_t bench_load_busy_cycles(uint8_t pct, uint32_t cpu_hz, uint32_t period_ms)
{
	if (pct > 100U) pct = 100U;
	uint64_t period_cyc = (uint64_t)cpu_hz / 1000U * period_ms;
	return (uint32_t)(period_cyc * pct / 100U / 2U);
}

uint8_t bench_load_get(void)
{
	return load_pct;
}

#ifdef BENCH_HOST
void bench_load_init(void) {}
void bench_load_set(uint8_t pct, int32_t prio)
{
	(void)prio;
	load_pct = pct;
	busy_cyc = bench_load_busy_cycles(pct, BENCH_CPU_HZ, BENCH_LOAD_PERIOD_MS);
}
#else
#include "cmsis_os.h"

static TaskHandle_t load_task[2];

static void load_entry(void *arg)
{
	uint32_t pin = (uint32_t)arg;
	TickType_t last = xTaskGetTickCount();
	for (;;)
	{
		vTaskDelayUntil(&last, pdMS_TO_TICKS(BENCH_LOAD_PERIOD_MS));
		uint32_t n = busy_cyc;
		if (n == 0U) continue;
		BENCH_PROBE_HI(pin);
		uint32_t t0 = bench_cyc();
		while ((uint32_t)(bench_cyc() - t0) < n) {}
		BENCH_PROBE_LO(pin);
	}
}

void bench_load_init(void)
{
	(void)xTaskCreate(load_entry, "load1", 128, (void *)BENCH_PIN_LOAD1, tskIDLE_PRIORITY + 1, &load_task[0]);
	(void)xTaskCreate(load_entry, "load2", 128, (void *)BENCH_PIN_LOAD2, tskIDLE_PRIORITY + 1, &load_task[1]);
	for (int i = 0; i < 2; i++)
	{
		if (load_task[i] != NULL) vTaskSuspend(load_task[i]);
	}
}

void bench_load_set(uint8_t pct, int32_t prio)
{
	load_pct = pct;
	busy_cyc = bench_load_busy_cycles(pct, BENCH_CPU_HZ, BENCH_LOAD_PERIOD_MS);
	for (int i = 0; i < 2; i++)
	{
		if (load_task[i] == NULL) continue;
		if (pct == 0U)
		{
			vTaskSuspend(load_task[i]);
		}
		else
		{
			/* CMSIS-RTOS2 osPriority_t maps 1:1 to FreeRTOS priorities in the CubeMX port. */
			vTaskPrioritySet(load_task[i], (UBaseType_t)prio);
			vTaskResume(load_task[i]);
		}
	}
}
#endif
