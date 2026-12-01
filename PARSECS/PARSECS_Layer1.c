//! \file	PARSECS_Layer1.c
//!
//! \brief	PARSECS Layer 1 (STM32 I2C DMA)
//!
//! Ports the PARSECS Layer 1 ring-buffer byte pump onto I2C DMA.
//! Master drives write-then-read rounds; slave runs in listen mode.
//! Only Layer 1 is node- and platform-dependent.
//! \addtogroup PARSECS_RT
//! @{
//! \addtogroup PARSECS-Low-Level-Substack
//! @{

#include "PARSECS_Layer1.h"
#include "PARSECS_Port.h"

#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>

#include "main.h"
#include "i2c.h"
#include "log.h"
#include "PARSECS_Bench.h"

#define DUMMY_BYTE                  0x00U
#define MAX_CONSEC_ERRORS           10U
/* A write plus repeated-START read takes about 60 us, so 5 ticks (~5 ms) is a
 * wide margin and keeps a hung round from adding 50 ms to the round trip. */
#define TRANSACTION_TIMEOUT_TICKS   5U

/* Test aid, off by default: define PARSECS_L1_FAULT_INJECT_EVERY (e.g. -D...=97)
 * to flip every Nth non-dummy byte this node sends, so the peer sees a CRC
 * error, answers NACK, and the ARQ retransmission shows up on the bus. */
#ifdef PARSECS_L1_FAULT_INJECT_EVERY
static uint32_t fault_inject_count = 0U;

static uint8_t fault_inject(uint8_t byte)
{
	if (++fault_inject_count >= PARSECS_L1_FAULT_INJECT_EVERY)
	{
		fault_inject_count = 0U;
		return (uint8_t)(byte ^ 0xFFU);
	}
	return byte;
}
#else
static inline uint8_t fault_inject(uint8_t byte) { return byte; }
#endif

#define LED_HEARTBEAT_Pin   LD4_Pin     /* green  */
#define LED_ACTIVITY_Pin    LD6_Pin     /* blue   */
#define LED_WARNING_Pin     LD3_Pin     /* orange */
#define LED_FAULT_Pin       LD5_Pin     /* red    */

static inline void led_heartbeat(void) { HAL_GPIO_TogglePin(GPIOD, LED_HEARTBEAT_Pin); }
static inline void led_activity(void)  { HAL_GPIO_TogglePin(GPIOD, LED_ACTIVITY_Pin); }
static inline void led_warn(void)      { HAL_GPIO_TogglePin(GPIOD, LED_WARNING_Pin); }
static inline void led_fault_on(void)  { HAL_GPIO_WritePin(GPIOD, LED_FAULT_Pin, GPIO_PIN_SET); }
static inline void led_fault_off(void) { HAL_GPIO_WritePin(GPIOD, LED_FAULT_Pin, GPIO_PIN_RESET); }

static volatile uint16_t error_count = 0U;
/* HAL ErrorCode of the most recent I2C error, printed with the resync logs. */
static volatile uint32_t last_error = 0U;

static void error_inc(void)
{
	uint32_t key = PARSECS_IrqLock();
	error_count++;
	PARSECS_IrqUnlock(key);
}

static void error_reset(void)
{
	uint32_t key = PARSECS_IrqLock();
	error_count = 0U;
	PARSECS_IrqUnlock(key);
}

/* Resets every I2C1 register from RCC. Part of the STM32F40x erratum
 * workaround for a locked BUSY flag (ES0182), on top of the SWRST that
 * HAL_I2C_Init already does. Call between HAL_I2C_DeInit and MX_I2C1_Init. */
static void i2c_peripheral_reset(void)
{
	__HAL_RCC_I2C1_FORCE_RESET();
	__HAL_RCC_I2C1_RELEASE_RESET();
}

#ifdef SPI_MASTER

/* No rounds before this tick, so slaves powered up together are listening first. */
#define L1_STARTUP_MS               100U
#define BUS_RECOVER_PULSES          9U
/* Resync when this many of the last 32 rounds failed. Failures that alternate
 * with good rounds never reach MAX_CONSEC_ERRORS, and a master left in a bad
 * state can produce them for seconds. About 5% of rounds fail normally. */
#define ROUND_WINDOW_MAX_FAILS      8U
/* Minimum time between two window resyncs. A slave that is not connected fails
 * every one of its rounds, and a resync cannot fix that. */
#define ROUND_WINDOW_HOLDOFF_MS     250U

typedef enum {
	BUS_IDLE = 0,
	BUS_SENDING,
	BUS_RECEIVING,
} bus_state_t;

static SLAVE *l1_active_slave = NULL;
/* Hot-plug probe round in flight to this (absent) slave. Exclusive with
 * l1_active_slave: a probe sends a dummy byte, drops the byte it reads and
 * never touches the slave's rings, l1_rounds or the bus error statistics. */
static SLAVE *l1_probe_slave = NULL;
static uint16_t active_i2c_address = 0U;
static volatile uint8_t tx_byte_val;
static volatile uint8_t rx_byte_val;
static volatile bus_state_t bus_state = BUS_IDLE;
static uint16_t wait_ticks = 0U;
static volatile bool hold_requested = false;
static volatile bool hold_active = false;
static uint16_t hold_wait = 0U;
/* Bit 0 is the latest round, 1 = failed. */
static volatile uint32_t round_history = 0U;
/* tx_byte_val came from the TX ring and leaves it once the slave ACKs it. */
static volatile bool tx_consume = false;
static uint32_t window_resync_tick = 0U;

static void round_done(bool failed)
{
	uint32_t key = PARSECS_IrqLock();
	round_history = (round_history << 1) | (failed ? 1U : 0U);
	PARSECS_IrqUnlock(key);
}

/* The slave the current round is addressed to, data or probe. */
static SLAVE *round_slave(void)
{
	return (l1_probe_slave != NULL) ? l1_probe_slave : l1_active_slave;
}

/* Hot-plug streaks. Written here (ISR or the L1 task path), read by
 * PARSECS_HotPlug_Task. Single byte stores, so no lock is needed. */
static void hp_round_ok(SLAVE *slave)
{
	if (slave == NULL) return;
	slave->hp_fail_streak = 0U;
	if (slave->hp_ok_streak < UINT8_MAX) slave->hp_ok_streak++;
}

/* The address was NACKed and nothing else went wrong: the only result that
 * says the slave is not there. */
static void hp_round_nacked(SLAVE *slave)
{
	if (slave == NULL) return;
	slave->hp_ok_streak = 0U;
	if (slave->hp_fail_streak < UINT8_MAX) slave->hp_fail_streak++;
}

/* Timeout, BERR, ARLO, HAL refusing the read: a bus or controller problem,
 * typically the contact bounce of another board being plugged in. It says
 * nothing about this slave, so it does not move it towards removal (in
 * date_noi_10 27 timeouts in a row took a connected comm out), but it does
 * break a run of good probes. */
static void hp_round_inconclusive(SLAVE *slave)
{
	if (slave == NULL) return;
	slave->hp_ok_streak = 0U;
}

/* While a board goes in or out, rounds can time out every few ms for seconds;
 * one line per second with a count keeps the log readable. */
#define TIMEOUT_LOG_PERIOD_MS   1000U
static uint32_t timeout_log_tick = 0U;
static uint32_t timeout_log_count = 0U;

static void i2c_quiesce(void)
{
	HAL_NVIC_DisableIRQ(I2C1_EV_IRQn);
	HAL_NVIC_DisableIRQ(I2C1_ER_IRQn);
	HAL_NVIC_DisableIRQ(DMA1_Stream0_IRQn);
	HAL_NVIC_DisableIRQ(DMA1_Stream6_IRQn);

	if (hi2c1.hdmarx != NULL) HAL_DMA_Abort(hi2c1.hdmarx);
	if (hi2c1.hdmatx != NULL) HAL_DMA_Abort(hi2c1.hdmatx);

	HAL_I2C_DeInit(&hi2c1);
	HAL_NVIC_ClearPendingIRQ(I2C1_EV_IRQn);
	HAL_NVIC_ClearPendingIRQ(I2C1_ER_IRQn);
	HAL_NVIC_ClearPendingIRQ(DMA1_Stream0_IRQn);
	HAL_NVIC_ClearPendingIRQ(DMA1_Stream6_IRQn);

	bus_state = BUS_IDLE;
	l1_active_slave = NULL;
	l1_probe_slave = NULL;
	wait_ticks = 0U;
	tx_consume = false;
	round_history = 0U;
}

static void i2c_restore(void)
{
	HAL_NVIC_EnableIRQ(DMA1_Stream0_IRQn);
	HAL_NVIC_EnableIRQ(DMA1_Stream6_IRQn);

	MX_I2C1_Init();
	bus_state = BUS_IDLE;
}

/* Open-drain, driven to state. ODR is written before the mode switch so the
 * pin does not glitch the other way when it becomes an output. */
static void bus_pin_output_od(uint16_t pin, GPIO_PinState state)
{
	GPIO_InitTypeDef gpio = {0};

	__HAL_RCC_GPIOB_CLK_ENABLE();
	HAL_GPIO_WritePin(GPIOB, pin, state);
	gpio.Pin = pin;
	gpio.Mode = GPIO_MODE_OUTPUT_OD;
	gpio.Pull = GPIO_NOPULL;
	gpio.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
	HAL_GPIO_Init(GPIOB, &gpio);
	HAL_GPIO_WritePin(GPIOB, pin, state);
}

/* Roughly 5 us, so the recovery clock stays well under 100 kHz. */
static void bus_delay(void)
{
	for (volatile uint32_t i = 0U; i < (SystemCoreClock / 1000000U); i++)
	{
	}
}

/* Clocks out a slave stuck in the middle of a byte, then sends a STOP.
 * Also clears the F4 erratum where a glitch leaves the BUSY flag locked. */
static void bus_recover(void)
{
	uint8_t pulse;

	bus_pin_output_od(GPIO_PIN_6, GPIO_PIN_SET);
	bus_pin_output_od(GPIO_PIN_7, GPIO_PIN_SET);
	bus_delay();

	for (pulse = 0U; pulse < BUS_RECOVER_PULSES; pulse++)
	{
		if (HAL_GPIO_ReadPin(GPIOB, GPIO_PIN_7) == GPIO_PIN_SET)
		{
			break;
		}
		HAL_GPIO_WritePin(GPIOB, GPIO_PIN_6, GPIO_PIN_RESET);
		bus_delay();
		HAL_GPIO_WritePin(GPIOB, GPIO_PIN_6, GPIO_PIN_SET);
		bus_delay();
	}

	/* SDA rising while SCL is high is the STOP. */
	HAL_GPIO_WritePin(GPIOB, GPIO_PIN_6, GPIO_PIN_RESET);
	bus_delay();
	HAL_GPIO_WritePin(GPIOB, GPIO_PIN_7, GPIO_PIN_RESET);
	bus_delay();
	HAL_GPIO_WritePin(GPIOB, GPIO_PIN_6, GPIO_PIN_SET);
	bus_delay();
	HAL_GPIO_WritePin(GPIOB, GPIO_PIN_7, GPIO_PIN_SET);
	bus_delay();
}

static void i2c_resync(void)
{
	i2c_quiesce();
	bus_recover();
	i2c_peripheral_reset();
	i2c_restore();
}

static void drive_lines_low(void)
{
	/* SCL first. SDA falling while SCL is high would be a START. */
	bus_pin_output_od(GPIO_PIN_6, GPIO_PIN_RESET);
	bus_pin_output_od(GPIO_PIN_7, GPIO_PIN_RESET);
	hold_active = true;
	hold_wait = 0U;
}

static void start_round(SLAVE *slave, bool probe)
{
	bool have_tx = (!probe) && !PARSECS_RingEmpty(&slave->l1_buffer_tx);
	if (!probe && !have_tx && PARSECS_RingFull(&slave->l1_buffer_rx))
	{
		return;
	}

	/* For a 1-byte DMA read HAL sets STOP twice: in I2C_Master_ADDR and again in
	 * I2C_DMAXferCplt. If the first STOP is already on the bus, the second stays
	 * pending and fires right after the next START, which leaves the master
	 * without its SB event until the round times out. With BUSY clear nothing
	 * is left to stop, so the bit can only be that stray request. */
	if (((hi2c1.Instance->CR1 & I2C_CR1_STOP) != 0U) &&
	    ((hi2c1.Instance->SR2 & I2C_SR2_BUSY) == 0U))
	{
		CLEAR_BIT(hi2c1.Instance->CR1, I2C_CR1_STOP);
	}

	tx_byte_val = have_tx ? PARSECS_BENCH_TX(fault_inject(PARSECS_RingPeekOne(&slave->l1_buffer_tx))) : DUMMY_BYTE;
	tx_consume = have_tx;
	active_i2c_address = slave->i2c_address;

	/* Counted even if the round fails, so an absent slave still runs down
	 * its ARQ timeout and ends up LINK_DOWN. A probe is not a round of the
	 * link, so it does not count. */
	if (!probe)
	{
		slave->l1_rounds++;
	}
	bus_state  = BUS_SENDING;
	wait_ticks = 0U;
	/* FIRST_FRAME: no STOP after the write, the read follows with a repeated
	 * START. A STOP and a new START about 2 us later is where the master and
	 * the slaves lost frame alignment. */
	if (HAL_I2C_Master_Seq_Transmit_DMA(&hi2c1, active_i2c_address, (uint8_t *)&tx_byte_val, 1U,
	                                     I2C_FIRST_FRAME) == HAL_OK)
	{
		led_activity();
	}
	else
	{
		/* HAL refused to start: the controller, not the slave, is the
		 * problem (BUSY locked by a glitch, handle not READY). Counted for
		 * probes too: with no slave polled only probes run, and without
		 * this count nothing would ever trigger the resync that clears it. */
		bus_state = BUS_IDLE;
		tx_consume = false;
		last_error = hi2c1.ErrorCode;
		error_inc();
		round_done(true);
	}
}

/* The slave ACKed the byte, so it leaves the TX ring. On a NACK or bus error
 * it stays and is sent again next round. */
void HAL_I2C_MasterTxCpltCallback(I2C_HandleTypeDef *hi2c)
{
	if (hi2c->Instance != I2C1) return;

	if (tx_consume && (l1_active_slave != NULL))
	{
		PARSECS_RingAdvanceRead(&l1_active_slave->l1_buffer_tx, 1U);
	}
	tx_consume = false;

	bus_state = BUS_RECEIVING;
	if (HAL_I2C_Master_Seq_Receive_DMA(hi2c, active_i2c_address, (uint8_t *)&rx_byte_val, 1U,
	                                    I2C_LAST_FRAME) != HAL_OK)
	{
		/* No STOP was sent after the write, so release the bus here. */
		SET_BIT(hi2c->Instance->CR1, I2C_CR1_STOP);
		bus_state = BUS_IDLE;
		hp_round_inconclusive(round_slave());
		last_error = hi2c->ErrorCode;
		error_inc();
		round_done(true);
	}
}

void HAL_I2C_MasterRxCpltCallback(I2C_HandleTypeDef *hi2c)
{
	if (hi2c->Instance != I2C1) return;

	if ((l1_active_slave != NULL) && !PARSECS_RingFull(&l1_active_slave->l1_buffer_rx))
	{
		PARSECS_RingWriteOne(&l1_active_slave->l1_buffer_rx, rx_byte_val);
	}
	else if (l1_active_slave != NULL)
	{
		led_warn();
	}
	bus_state = BUS_IDLE;
	hp_round_ok(round_slave());
	led_heartbeat();
	led_fault_off();
	error_reset();
	if (l1_probe_slave == NULL)
	{
		round_done(false);
	}
}

void HAL_I2C_ErrorCallback(I2C_HandleTypeDef *hi2c)
{
	if (hi2c->Instance != I2C1) return;

	/* A probe of an address nobody answers ends here with only AF set;
	 * that is the expected result, not a bus problem. Anything else (BERR,
	 * ARLO, a glitch while a board is plugged in) is, and must be able to
	 * lead to a resync even when only probes run. Only a clean AF counts
	 * towards taking a slave out. */
	if (hi2c->ErrorCode == HAL_I2C_ERROR_AF)
	{
		hp_round_nacked(round_slave());
	}
	else
	{
		hp_round_inconclusive(round_slave());
	}
	if ((l1_probe_slave == NULL) || ((hi2c->ErrorCode & ~HAL_I2C_ERROR_AF) != 0U))
	{
		error_inc();
		round_done(true);
	}
	last_error = hi2c->ErrorCode;
	tx_consume = false;
	bus_state = BUS_IDLE;
}

void PARSECS_Layer1_Init(void)
{
	bus_state = BUS_IDLE;
	l1_active_slave = NULL;
	l1_probe_slave = NULL;
	active_i2c_address = 0U;
	wait_ticks = 0U;
	hold_requested = false;
	hold_active = false;
	hold_wait = 0U;
	round_history = 0U;
	tx_consume = false;
	error_reset();
}

bool PARSECS_Layer1_HoldLinesLow(void)
{
	if (hold_active)
	{
		return true;
	}

	/* Stop new rounds immediately. An in-flight byte is allowed to finish. */
	hold_requested = true;
	if (bus_state != BUS_IDLE)
	{
		if (++hold_wait <= TRANSACTION_TIMEOUT_TICKS)
		{
			return false;
		}
	}

	i2c_quiesce();
	drive_lines_low();
	error_reset();
	return true;
}

void PARSECS_Layer1_ReleaseLines(void)
{
	if (!hold_active)
	{
		return;
	}

	/* SDA first, while SCL is still low, so the rising edge is not a STOP. */
	HAL_GPIO_WritePin(GPIOB, GPIO_PIN_7, GPIO_PIN_SET);
	HAL_GPIO_WritePin(GPIOB, GPIO_PIN_6, GPIO_PIN_SET);
	hold_requested = false;
	hold_active = false;
	hold_wait = 0U;
	error_reset();
	led_fault_off();
	i2c_restore();
}

static void layer1_master_step(SLAVE *slave, bool probe)
{
	if (hold_requested || (HAL_GetTick() < L1_STARTUP_MS))
	{
		return;
	}

	if (bus_state != BUS_IDLE)
	{
		if (++wait_ticks > TRANSACTION_TIMEOUT_TICKS)
		{
			hp_round_inconclusive(round_slave());
			i2c_resync();
			led_fault_on();
			error_inc();
			wait_ticks = 0U;
			timeout_log_count++;
			if ((HAL_GetTick() - timeout_log_tick) >= TIMEOUT_LOG_PERIOD_MS)
			{
				LOG_SERIAL("[Master] L1 resync (timeout) x%lu err=0x%02lX\n",
				           (unsigned long)timeout_log_count, (unsigned long)last_error);
				timeout_log_tick = HAL_GetTick();
				timeout_log_count = 0U;
			}
		}
	}
	else
	{
		wait_ticks = 0U;
	}

	if (bus_state == BUS_IDLE)
	{
		if (probe)
		{
			l1_active_slave = NULL;
			l1_probe_slave = slave;
		}
		else
		{
			l1_active_slave = slave;
			l1_probe_slave = NULL;
		}
		start_round(slave, probe);
	}

	if (error_count >= MAX_CONSEC_ERRORS)
	{
		i2c_resync();
		led_fault_on();
		error_reset();
		LOG_SERIAL("[Master] L1 I2C resync err=0x%02lX\n", (unsigned long)last_error);
	}
	else if (((uint32_t)__builtin_popcount(round_history) >= ROUND_WINDOW_MAX_FAILS) &&
	         ((HAL_GetTick() - window_resync_tick) >= ROUND_WINDOW_HOLDOFF_MS))
	{
		window_resync_tick = HAL_GetTick();
		i2c_resync();
		led_fault_on();
		error_reset();
		LOG_SERIAL("[Master] L1 resync (window) err=0x%02lX\n", (unsigned long)last_error);
	}
}

void PARSECS_LAYER1(SLAVE *slave)
{
	layer1_master_step(slave, false);
}

/* One round to an absent slave's address, to see whether it answers. The
 * result only feeds the hot-plug streaks. Same write + repeated-START read as
 * a data round, so the slave sees nothing new on the bus. */
void PARSECS_LAYER1_Probe(SLAVE *slave)
{
	layer1_master_step(slave, true);
}

#else /* slave */

typedef enum { PHASE_RECEIVE, PHASE_TRANSMIT } phase_t;

/* Ticks slave_stuck() may stay true before a resync.
 * A real 1-byte transfer takes about 50 us at 400 kHz. */
#define SLAVE_STUCK_TICKS   5U
#define SLAVE_SCL_PIN       GPIO_PIN_6
#define SLAVE_SDA_PIN       GPIO_PIN_7

static volatile bool listening = false;
static volatile bool resync_requested = false;
static uint16_t stuck_ticks = 0U;
/* Bumped by every I2C callback for this slave (address match, byte received,
 * end of a read). The I2C and DMA interrupts share one priority, so they never
 * preempt each other and the increment needs no lock; the task only reads it. */
static volatile uint32_t i2c_events = 0U;
static uint32_t stuck_last_events = 0U;
static volatile phase_t phase = PHASE_RECEIVE;
static volatile uint8_t rx_byte_val;
static volatile uint8_t tx_byte_val;
/* tx_byte_val came from the TX ring and leaves it once the master has clocked
 * it out and NACKed it, which ends the read. On a bus error it stays. */
static volatile bool tx_pending = false;

static void start_listen(void)
{
	phase = PHASE_RECEIVE;
	listening = (HAL_I2C_EnableListen_IT(&hi2c1) == HAL_OK);
}

/* The registers and pin levels are captured before the reset so the log shows
 * the state the slave was stuck in. */
static void i2c_resync(const char *reason)
{
	uint32_t sr1;
	uint32_t sr2;
	uint32_t state;
	uint32_t err;
	unsigned int scl;
	unsigned int sda;

	HAL_NVIC_DisableIRQ(I2C1_EV_IRQn);
	HAL_NVIC_DisableIRQ(I2C1_ER_IRQn);
	HAL_NVIC_DisableIRQ(DMA1_Stream0_IRQn);
	HAL_NVIC_DisableIRQ(DMA1_Stream6_IRQn);

	sr1 = hi2c1.Instance->SR1;
	sr2 = hi2c1.Instance->SR2;
	state = (uint32_t)hi2c1.State;
	err = last_error;
	scl = (HAL_GPIO_ReadPin(GPIOB, SLAVE_SCL_PIN) == GPIO_PIN_SET) ? 1U : 0U;
	sda = (HAL_GPIO_ReadPin(GPIOB, SLAVE_SDA_PIN) == GPIO_PIN_SET) ? 1U : 0U;

	if (hi2c1.hdmarx != NULL) HAL_DMA_Abort(hi2c1.hdmarx);
	if (hi2c1.hdmatx != NULL) HAL_DMA_Abort(hi2c1.hdmatx);

	HAL_I2C_DeInit(&hi2c1);
	i2c_peripheral_reset();
	HAL_NVIC_ClearPendingIRQ(I2C1_EV_IRQn);
	HAL_NVIC_ClearPendingIRQ(I2C1_ER_IRQn);
	HAL_NVIC_ClearPendingIRQ(DMA1_Stream0_IRQn);
	HAL_NVIC_ClearPendingIRQ(DMA1_Stream6_IRQn);
	led_fault_on();

	HAL_NVIC_EnableIRQ(DMA1_Stream0_IRQn);
	HAL_NVIC_EnableIRQ(DMA1_Stream6_IRQn);

	MX_I2C1_Init();
	listening = false;
	resync_requested = false;
	tx_pending = false;
	stuck_ticks = 0U;
	error_reset();
	phase = PHASE_RECEIVE;

	LOG_SERIAL("[Slave]  L1 resync (%s) err=0x%02lX sr1=0x%04lX sr2=0x%04lX st=0x%02lX scl=%u sda=%u\n",
	           reason, (unsigned long)err, (unsigned long)sr1, (unsigned long)sr2,
	           (unsigned long)state, scl, sda);
}

/* True when SCL and SDA stay high for the whole sampling loop (~5 us at
 * 168 MHz, longer than any SCL high phase inside a 400 kHz transfer). Called
 * with interrupts off, so the samples are contiguous. */
#define BUS_IDLE_SAMPLES    100U
static bool bus_idle_now(void)
{
	const uint32_t both = (uint32_t)(SLAVE_SCL_PIN | SLAVE_SDA_PIN);
	uint32_t i;
	for (i = 0U; i < BUS_IDLE_SAMPLES; i++)
	{
		if ((GPIOB->IDR & both) != both)
		{
			return false;
		}
	}
	return true;
}

/* Any one of these held for SLAVE_STUCK_TICKS, with no I2C callback in
 * between, means the slave will not recover on its own:
 * - HAL in BUSY_*_LISTEN: after an error in listen mode HAL keeps State at
 *   LISTEN, so EnableListen_IT returns HAL_BUSY and nobody restarts the slave.
 * - SCL low with SDA high: a stretch that does not end. This covers an ADDR or
 *   BTF left set (the peripheral holds SCL while either is set) and a TX
 *   started without DMA. Both lines low is the master holding the bus on
 *   purpose, so it does not count. A stretch by the other slave also matches;
 *   resyncing an idle slave then is harmless.
 * - BUSY with both lines high: STM32F40x erratum (ES0182), a glitch on the
 *   analog filter locks BUSY although the bus is free.
 *
 * The task must not read SR1 or SR2 while an address match can happen.
 * Reading SR1 with ADDR set and then SR2 clears ADDR in hardware, and the HAL
 * slave ISR reads SR2 first and SR1 second. A task read of SR1 that lands in
 * the few cycles between ADDR being set and the ISR starting therefore turns
 * the ISR's own SR2 read into the clearing read: the ISR then sees ADDR clear,
 * AddrCallback never runs, no DMA is started and the slave stretches SCL
 * until the next resync. The slave tick drifts against the master's rounds,
 * so this used to hit one read address every ~41 s. The status registers are
 * now read only with interrupts off and after SCL and SDA have stayed high
 * for several us: a new START needs about 25 us before it can set ADDR. */
static bool slave_stuck(void)
{
	uint32_t lines = GPIOB->IDR & (uint32_t)(SLAVE_SCL_PIN | SLAVE_SDA_PIN);
	bool scl = ((lines & SLAVE_SCL_PIN) != 0U);
	bool sda = ((lines & SLAVE_SDA_PIN) != 0U);
	bool busy_locked = false;

	if ((hi2c1.State == HAL_I2C_STATE_BUSY_RX_LISTEN) ||
	    (hi2c1.State == HAL_I2C_STATE_BUSY_TX_LISTEN))
	{
		return true;
	}

	if (!scl && sda)
	{
		return true;
	}

	if (scl && sda)
	{
		uint32_t key = PARSECS_IrqLock();
		if (bus_idle_now())
		{
			uint32_t sr1 = hi2c1.Instance->SR1;
			uint32_t sr2 = hi2c1.Instance->SR2;
			busy_locked = ((sr2 & I2C_SR2_BUSY) != 0U) && ((sr1 & I2C_SR1_ADDR) == 0U);
		}
		PARSECS_IrqUnlock(key);
	}
	return busy_locked;
}

void HAL_I2C_AddrCallback(I2C_HandleTypeDef *hi2c, uint8_t TransferDirection,
                          uint16_t AddrMatchCode)
{
	SLAVE *slave = &slaves[0];
	if (hi2c->Instance != I2C1) return;
	(void)AddrMatchCode;
	i2c_events++;

	if (TransferDirection == I2C_DIRECTION_TRANSMIT)
	{
		phase = PHASE_RECEIVE;
		if (HAL_I2C_Slave_Seq_Receive_DMA(hi2c, (uint8_t *)&rx_byte_val, 1U,
		                                   I2C_FIRST_AND_LAST_FRAME) != HAL_OK)
		{
			error_inc();
			listening = false;
		}
	}
	else
	{
		phase = PHASE_TRANSMIT;
		bool have_tx = !PARSECS_RingEmpty(&slave->l1_buffer_tx);
		tx_byte_val = have_tx ? PARSECS_BENCH_TX(fault_inject(PARSECS_RingPeekOne(&slave->l1_buffer_tx))) : DUMMY_BYTE;
		tx_pending = have_tx;
		if (HAL_I2C_Slave_Seq_Transmit_DMA(hi2c, (uint8_t *)&tx_byte_val, 1U,
		                                    I2C_FIRST_AND_LAST_FRAME) != HAL_OK)
		{
			tx_pending = false;
			error_inc();
			listening = false;
		}
	}
}

void HAL_I2C_SlaveRxCpltCallback(I2C_HandleTypeDef *hi2c)
{
	SLAVE *slave = &slaves[0];
	if (hi2c->Instance != I2C1) return;
	i2c_events++;

	if (!PARSECS_RingFull(&slave->l1_buffer_rx))
	{
		PARSECS_RingWriteOne(&slave->l1_buffer_rx, rx_byte_val);
	}
}

void HAL_I2C_SlaveTxCpltCallback(I2C_HandleTypeDef *hi2c)
{
	if (hi2c->Instance != I2C1) return;
}

/* Called by the master's NACK after a read (I2C_Slave_AF) and again by the
 * STOP that follows, so tx_pending is cleared on the first call. */
void HAL_I2C_ListenCpltCallback(I2C_HandleTypeDef *hi2c)
{
	if (hi2c->Instance != I2C1) return;
	i2c_events++;

	if (phase == PHASE_TRANSMIT)
	{
		if (tx_pending)
		{
			PARSECS_RingAdvanceRead(&slaves[0].l1_buffer_tx, 1U);
			tx_pending = false;
		}
		/* Single 32-bit store; the task side only reads it, which is atomic on M4. */
		slaves[0].l1_rounds++;
		led_activity();
		led_heartbeat();
		led_fault_off();
		error_reset();
	}

	listening = (HAL_I2C_EnableListen_IT(hi2c) == HAL_OK);
}

void HAL_I2C_ErrorCallback(I2C_HandleTypeDef *hi2c)
{
	if (hi2c->Instance != I2C1) return;

	error_inc();
	last_error = hi2c->ErrorCode;
	tx_pending = false;
	listening = false;
	resync_requested = true;
}

void PARSECS_Layer1_Init(void)
{
	listening = false;
	resync_requested = false;
	tx_pending = false;
	stuck_ticks = 0U;
	phase = PHASE_RECEIVE;
	error_reset();
	start_listen();
}

void PARSECS_LAYER1(SLAVE *slave)
{
	(void)slave;

	if (resync_requested)
	{
		i2c_resync("error");
	}

	/* slave_stuck() samples the lines, BUSY and the HAL state once per tick.
	 * Each of its conditions is also true for a few us inside any normal
	 * round, and the slave tick drifts against the master's rounds (separate
	 * crystals, ~20 us/s), so for tens of ms at a time every sample can land
	 * inside a round. The condition alone then looked like a 5 ms hang and the
	 * resync reset the peripheral in the middle of a transfer (NACKed read
	 * address, lost byte). A real hang also stops the I2C callbacks, so a
	 * stuck tick now only counts when no callback ran since the last tick. */
	uint32_t events_now = i2c_events;
	bool progress = (events_now != stuck_last_events);
	bool stuck_now = slave_stuck();
	stuck_last_events = events_now;

	if (stuck_now && !progress)
	{
		if (++stuck_ticks > SLAVE_STUCK_TICKS)
		{
			i2c_resync("stuck");
		}
	}
	else
	{
		stuck_ticks = 0U;
	}

	if (!listening)
	{
		start_listen();
		if (!listening)
		{
			error_inc();
		}
	}

	if (error_count >= MAX_CONSEC_ERRORS)
	{
		i2c_resync("errors");
	}
}

#endif

//! @}

//! @}
