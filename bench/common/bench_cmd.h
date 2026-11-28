#ifndef BENCH_CMD_H
#define BENCH_CMD_H

/* USB CDC commands, one per line ('\n' or '\r' terminated), on every board:
 *
 *   RUN <exp> <params> <target> <min_s> <max_s>
 *   STOP
 *   STATUS
 *   CONFIG?
 *   EVREMOTE <n>      (master only: events counted by the slaves, sent by runner.py)
 *   RESET             (system reset, NVIC_SystemReset; refused during a run, send STOP first)
 *
 * <params> and <target> are comma-separated key=value lists ("-" = empty):
 *   params: w=1|2  slaves=<mask: 1 comm, 2 mobility, 4 pm>  pause=<ms>
 *           fm=none|bern|per  p=<prob, e.g. 1e-3>  n=<period>  fdir=m|s|both  fseed=<u32>
 *           hold=<ms>  hold_every=<cycles>
 *           nrst=<ms>  nrst_mean=<ms>  nrst_seed=<u32>
 *           load=<0..100>  lprio=<CMSIS osPriority>  warm=<s>  id=<expected identity, slave>
 *   target: n=<requests per slave>  ev=<events>
 * Example: RUN E3 w=1,slaves=3,fm=bern,p=1e-3,fdir=both,fseed=7,warm=30 n=1000,ev=300 120 1200 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum
{
	BENCH_CMD_NONE = 0,
	BENCH_CMD_RUN,
	BENCH_CMD_STOP,
	BENCH_CMD_STATUS,
	BENCH_CMD_CONFIG,
	BENCH_CMD_EVREMOTE,
	BENCH_CMD_RESET,
	BENCH_CMD_INVALID,
} bench_cmd_kind_t;

typedef struct
{
	char exp[16];
	uint8_t work;
	uint8_t slaves_mask;
	uint16_t pause_ms;
	uint8_t fault_mode;     /* bench_fault_mode_t */
	uint32_t p_ppb;
	uint32_t period;
	uint8_t fault_dir;      /* BENCH_DIR_* */
	uint32_t fault_seed;
	uint32_t hold_ms;
	uint32_t hold_every;
	uint32_t nrst_ms;
	uint32_t nrst_mean_ms;
	uint32_t nrst_seed;
	uint8_t load_pct;
	int32_t load_prio;
	uint32_t warm_s;
	uint8_t identity;       /* 0 = not checked */
	uint32_t target_n;
	uint32_t target_ev;
	uint32_t min_s;
	uint32_t max_s;
	char params[112];       /* echoed in RUN_START */
	char target[32];
} bench_run_params_t;

typedef struct
{
	bench_cmd_kind_t kind;
	bench_run_params_t run;
	uint32_t value;
	char err[48];
} bench_cmd_t;

/* Pure parser (host-tested). Returns the kind; on BENCH_CMD_INVALID err is set. */
bench_cmd_kind_t bench_cmd_parse(const char *line, bench_cmd_t *out);
void bench_run_params_default(bench_run_params_t *p);

/* Byte input from CDC_Receive_FS (ISR context). Call it from the USER CODE
 * section of usbd_cdc_if.c: bench_cmd_rx(Buf, *Len); */
void bench_cmd_rx(const uint8_t *buf, uint32_t len);
/* Task side: copies the next complete line (without terminator) into line. */
bool bench_cmd_get_line(char *line, size_t cap);

#endif
