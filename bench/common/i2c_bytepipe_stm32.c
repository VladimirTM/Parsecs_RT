/* HAL glue of i2c_bytepipe for STM32F4 (I2C1, DMA1 Stream0 RX / Stream6 TX,
 * same peripheral setup as the PARSECS projects). Target only. Defines the HAL
 * I2C callbacks, so it must not be linked with PARSECS_Layer1.c. */
#ifndef BENCH_HOST

#include "i2c_bytepipe.h"
#include "bench_probe.h"
#include "i2c.h"

static int st(HAL_StatusTypeDef s)
{
	return (s == HAL_OK) ? 0 : -1;
}

static int m_write(uint8_t a, const uint8_t *b, uint16_t n)
{
	return st(HAL_I2C_Master_Seq_Transmit_DMA(&hi2c1, (uint16_t)(a << 1), (uint8_t *)b, n, I2C_FIRST_FRAME));
}

static int m_read(uint8_t a, uint8_t *b, uint16_t n)
{
	return st(HAL_I2C_Master_Seq_Receive_DMA(&hi2c1, (uint16_t)(a << 1), b, n, I2C_LAST_FRAME));
}

/* Round timeout: abort DMA and re-initialise the peripheral (also frees a
 * slave that holds SCL). */
static void m_abort(void)
{
	(void)HAL_I2C_DeInit(&hi2c1);
	MX_I2C1_Init();
}

static int s_listen(void)
{
	return st(HAL_I2C_EnableListen_IT(&hi2c1));
}

static int s_rx_start(uint8_t *b, uint16_t n)
{
	return st(HAL_I2C_Slave_Seq_Receive_DMA(&hi2c1, b, n, I2C_FIRST_FRAME));
}

/* The master switched to read before the K+1 bytes arrived (its write was
 * shorter). Stop the RX DMA here, without HAL_DMA_Abort_IT: the abort path of
 * HAL_I2C_Slave_Seq_Transmit_DMA would end in HAL_I2C_ErrorCallback. */
static uint16_t s_rx_stop(void)
{
	uint16_t rem = (uint16_t)__HAL_DMA_GET_COUNTER(hi2c1.hdmarx);
	CLEAR_BIT(hi2c1.Instance->CR2, I2C_CR2_DMAEN);
	(void)HAL_DMA_Abort(hi2c1.hdmarx);
	hi2c1.State = HAL_I2C_STATE_LISTEN;
	hi2c1.XferCount = 0U;
	return rem;
}

static int s_tx_start(const uint8_t *b, uint16_t n)
{
	return st(HAL_I2C_Slave_Seq_Transmit_DMA(&hi2c1, (uint8_t *)b, n, I2C_LAST_FRAME));
}

static uint16_t s_tx_remaining(void)
{
	return (uint16_t)__HAL_DMA_GET_COUNTER(hi2c1.hdmatx);
}

const bp_ops_t bp_stm32_ops = {m_write, m_read, m_abort, s_listen, s_rx_start, s_rx_stop, s_tx_start, s_tx_remaining};

static int err_kind(I2C_HandleTypeDef *h)
{
	return (h->ErrorCode == HAL_I2C_ERROR_AF) ? BP_ERR_AF : BP_ERR_OTHER;
}

void HAL_I2C_MasterTxCpltCallback(I2C_HandleTypeDef *h)
{
	if (h->Instance != I2C1) return;
	BENCH_PROBE_HI(BENCH_PIN_ISR);
	bp_on_master_write_done();
	BENCH_PROBE_LO(BENCH_PIN_ISR);
}

void HAL_I2C_MasterRxCpltCallback(I2C_HandleTypeDef *h)
{
	if (h->Instance != I2C1) return;
	BENCH_PROBE_HI(BENCH_PIN_ISR);
	bp_on_master_read_done();
	BENCH_PROBE_LO(BENCH_PIN_ISR);
}

void HAL_I2C_AddrCallback(I2C_HandleTypeDef *h, uint8_t dir, uint16_t code)
{
	(void)code;
	if (h->Instance != I2C1) return;
	BENCH_PROBE_HI(BENCH_PIN_ISR);
	bp_on_slave_addr(dir == I2C_DIRECTION_TRANSMIT);
	BENCH_PROBE_LO(BENCH_PIN_ISR);
}

void HAL_I2C_SlaveRxCpltCallback(I2C_HandleTypeDef *h)
{
	if (h->Instance != I2C1) return;
	BENCH_PROBE_HI(BENCH_PIN_ISR);
	bp_on_slave_rx_done();
	BENCH_PROBE_LO(BENCH_PIN_ISR);
}

void HAL_I2C_SlaveTxCpltCallback(I2C_HandleTypeDef *h)
{
	(void)h;   /* the commit happens on the NACK (ListenCplt) */
}

void HAL_I2C_ListenCpltCallback(I2C_HandleTypeDef *h)
{
	if (h->Instance != I2C1) return;
	BENCH_PROBE_HI(BENCH_PIN_ISR);
	bp_on_slave_listen_done();
	BENCH_PROBE_LO(BENCH_PIN_ISR);
}

void HAL_I2C_ErrorCallback(I2C_HandleTypeDef *h)
{
	if (h->Instance != I2C1) return;
	BENCH_PROBE_HI(BENCH_PIN_ISR);
	if (bp_is_master())
	{
		bp_on_master_error(err_kind(h));
	}
	else if (err_kind(h) == BP_ERR_AF)
	{
		/* NACK of the last read byte: in listen mode HAL reports it as ListenCplt; an AF here is the same end of a read */
		bp_on_slave_listen_done();
	}
	else
	{
		bp_on_slave_error(err_kind(h));
	}
	BENCH_PROBE_LO(BENCH_PIN_ISR);
}

#endif
