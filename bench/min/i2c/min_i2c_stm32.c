/* Target side of the MIN adapter: the HAL glue of the byte channel
 * (bench/common/i2c_bytepipe_stm32.c, I2C1 + DMA, the same peripheral setup
 * as PARSECS) and the re-initialisation after a bus hold (E4). */
#ifndef BENCH_HOST

#include "bmin.h"
#include "i2c.h"

extern const bp_ops_t bp_stm32_ops;

const bp_ops_t *bmin_bus_ops(void)
{
	return &bp_stm32_ops;
}

/* Called by bench_fault when a hold ends (master): the pins are back on I2C;
 * reset the peripheral like the PARSECS demo did (MX_I2C1_Init after the
 * hold). A round cut by the hold ends through the byte channel's timeout. */
void bench_transport_bus_reinit(void)
{
	(void)HAL_I2C_DeInit(&hi2c1);
	MX_I2C1_Init();
}

#endif
