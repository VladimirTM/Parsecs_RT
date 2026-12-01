#include "bench_probe.h"

#if defined(BENCH) && !defined(BENCH_HOST)
#include "stm32f4xx_hal.h"

/* PE8..PE10 (all boards) and PE7, PE11, PE12, PE14, PE15 (master) push-pull outputs, low. On the master PE13 is open drain and
 * released (NRST of mobility has its own pull-up) and PE14 is the run marker. */
void bench_probe_init(bool is_master)
{
	GPIO_InitTypeDef g = {0};
	__HAL_RCC_GPIOE_CLK_ENABLE();

	g.Pin = GPIO_PIN_8 | GPIO_PIN_9 | GPIO_PIN_10;
	if (is_master)
	{
		g.Pin |= GPIO_PIN_7 | GPIO_PIN_11 | GPIO_PIN_12 | GPIO_PIN_14 | GPIO_PIN_15;
	}
	g.Mode = GPIO_MODE_OUTPUT_PP;
	g.Pull = GPIO_NOPULL;
	g.Speed = GPIO_SPEED_FREQ_LOW;
	HAL_GPIO_WritePin(GPIOE, (uint16_t)g.Pin, GPIO_PIN_RESET);
	HAL_GPIO_Init(GPIOE, &g);

	if (is_master)
	{
		HAL_GPIO_WritePin(GPIOE, GPIO_PIN_13, GPIO_PIN_SET);
		g.Pin = GPIO_PIN_13;
		g.Mode = GPIO_MODE_OUTPUT_OD;
		HAL_GPIO_Init(GPIOE, &g);
	}
}
#elif defined(BENCH)
void bench_probe_init(bool is_master)
{
	(void)is_master;
}
#endif
