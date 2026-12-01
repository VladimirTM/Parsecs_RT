#include "bench_app.h"
#include "bench_config.h"
#include "bench_fault.h"
#include "bench_load.h"
#include "bench_log.h"
#include "bench_port.h"
#include "bench_probe.h"
#include "bench_time.h"

#include <string.h>

#ifndef BENCH_HOST
#include "FreeRTOS.h"
#include "task.h"
#endif

const uint8_t bench_slave_addr[3] = {0x08U, 0x09U, 0x0AU};
const uint8_t bench_slave_identity[3] = {42U, 43U, 44U};

#define FLUSH_LINES_PER_TICK 8U

typedef enum
{
	S_IDLE = 0,
	S_SEND,
	S_WAIT,
	S_PAUSE,
	S_ENDING,   /* draining buffered lines before RUN_END */
} state_t;

static const char *const state_name[] = {"idle", "send", "wait", "pause", "ending"};
static const char *end_reason;
/* RESET command: reset after BENCH_RESET_DELAY_MS so the OK line leaves over USB. */
#define BENCH_RESET_DELAY_MS 50U
static bool reset_pending;
static uint32_t reset_at_ms;

static bench_role_t role;
static uint8_t self_idx;
static state_t st;
static bench_run_params_t run;
static bool warm;              /* true until WARMUP_END */
static uint32_t run_start_ms, warm_end_ms, pause_start_ms, send_ms;
static uint32_t cycle, seq, cur_slave;
static uint32_t t_send;
static bool send_pending, stop_req;
static uint32_t n_req[BENCH_MAX_SLAVES], n_pass[BENCH_MAX_SLAVES], n_fail[BENCH_MAX_SLAVES];
static uint32_t n_corrupt, n_late, ev_remote, ev_base;
static uint32_t slave_req, slave_bad, last_stat_ms;
static uint8_t req_buf[BENCH_RESP_MAX], resp_buf[BENCH_RESP_MAX];
static uint64_t run_t0;
static uint32_t idle_last, idle_cyc;
static uint64_t idle_t0;

/* Late or duplicate responses are buffered and written in the pause. */
#define LATE_BUF 16U
static struct
{
	uint32_t seq;
	uint32_t t;
	uint8_t slave;
} late_buf[LATE_BUF];
static uint32_t late_head, late_tail;

static uint32_t late_flush(uint32_t max_lines);

static struct
{
	const char *name;
	void *handle;
} tasks[8];
static uint32_t n_tasks;

/* ---------------------------------------------------------------- W2 ---- */

static uint32_t w2_state(uint32_t seq_)
{
	uint32_t s = seq_ * 2654435761UL ^ 0xA5A5A5A5UL;
	return (s != 0U) ? s : 0x9E3779B9UL;
}

void bench_w2_fill(uint32_t seq_, uint8_t *buf, uint16_t len)
{
	uint32_t s = w2_state(seq_);
	for (uint16_t i = 0U; i < len; i++)
	{
		if (i < 4U)
		{
			buf[i] = (uint8_t)(seq_ >> (8U * i));
		}
		else
		{
			if (((i - 4U) & 3U) == 0U)
			{
				(void)bench_lfsr_next(&s);
			}
			buf[i] = (uint8_t)(s >> (8U * ((i - 4U) & 3U)));
		}
	}
}

static bool w2_matches(uint32_t seq_, const uint8_t *buf, uint16_t len)
{
	uint32_t s = w2_state(seq_);
	for (uint16_t i = 4U; i < len; i++)
	{
		if (((i - 4U) & 3U) == 0U)
		{
			(void)bench_lfsr_next(&s);
		}
		if (buf[i] != (uint8_t)(s >> (8U * ((i - 4U) & 3U))))
		{
			return false;
		}
	}
	return true;
}

bench_w2_result_t bench_w2_check(uint32_t expected_seq, const uint8_t *buf, uint16_t len, uint32_t *got_seq)
{
	if (len != BENCH_W2_LEN)
	{
		return BENCH_W2_CORRUPT;
	}
	uint32_t got = (uint32_t)buf[0] | ((uint32_t)buf[1] << 8) | ((uint32_t)buf[2] << 16) | ((uint32_t)buf[3] << 24);
	if (got_seq != NULL)
	{
		*got_seq = got;
	}
	if (!w2_matches(got, buf, len))
	{
		return BENCH_W2_CORRUPT;
	}
	if (got == expected_seq)
	{
		return BENCH_W2_OK;
	}
	return ((int32_t)(expected_seq - got) > 0) ? BENCH_W2_STALE : BENCH_W2_CORRUPT;
}

/* ------------------------------------------------------------ helpers ---- */

static uint32_t now_ms(void)
{
	return bench_port_ms();
}

static uint32_t uid_word(int i)
{
#ifdef BENCH_HOST
	return bench_host_uid[i];
#else
	return ((const volatile uint32_t *)UID_BASE)[i];
#endif
}

static uint32_t events_local(void)
{
	return bench_fault_event_count(BENCH_EV_INJ) + bench_fault_event_count(BENCH_EV_HOLD_START) +
	       bench_fault_event_count(BENCH_EV_NRST_ASSERT);
}

static uint32_t events_since_warm(void)
{
	return events_local() - ev_base + ev_remote;
}

static uint32_t min_requests(void)
{
	uint32_t m = 0xFFFFFFFFUL;
	for (uint32_t i = 0U; i < BENCH_MAX_SLAVES; i++)
	{
		if ((run.slaves_mask & (1U << i)) != 0U && n_req[i] < m)
		{
			m = n_req[i];
		}
	}
	return (m == 0xFFFFFFFFUL) ? 0U : m;
}

void bench_app_register_task(const char *name, void *handle)
{
	if (n_tasks < 8U)
	{
		tasks[n_tasks].name = name;
		tasks[n_tasks].handle = handle;
		n_tasks++;
	}
}

void bench_app_idle_hook(void)
{
	/* Consecutive idle-hook calls close together mean the CPU idled between them. */
	uint32_t c = bench_cyc();
	uint32_t d = c - idle_last;
	if (d < 2000U)
	{
		idle_cyc += d;
	}
	idle_last = c;
}

void bench_app_boot_header(void)
{
	bench_logf("BOOT role=%s stack=%s cfg=%s git=%s uid=%08lx%08lx%08lx self=%u cpu_hz=%lu tick_hz=1000 cc=\"%s\" flags=\"%s\"\n",
	           role == BENCH_ROLE_MASTER ? "master" : "slave", BENCH_STACK, BENCH_CONFIG, BENCH_GIT_HASH,
	           (unsigned long)uid_word(0), (unsigned long)uid_word(1), (unsigned long)uid_word(2),
	           (unsigned)self_idx, (unsigned long)BENCH_CPU_HZ, __VERSION__, BENCH_CFLAGS);
}

void bench_app_init(bench_role_t r, uint8_t self_index)
{
	role = r;
	self_idx = self_index;
	st = S_IDLE;
	bench_time_init();
	bench_probe_init(r == BENCH_ROLE_MASTER);
	bench_fault_init(r == BENCH_ROLE_MASTER);
	if (r == BENCH_ROLE_MASTER)
	{
		bench_load_init();
	}
	idle_last = bench_cyc();
	bench_app_boot_header();
}

bool bench_app_running(void)
{
	return st != S_IDLE;
}

static void log_status(void)
{
	char a[21];
	bench_logf("STATUS state=%s exp=%s warm=%u n0=%lu n1=%lu n2=%lu ev=%lu elapsed_ms=%lu t=%s\n",
	           state_name[st], st == S_IDLE ? "-" : run.exp, warm ? 1U : 0U, (unsigned long)n_req[0],
	           (unsigned long)n_req[1], (unsigned long)n_req[2], (unsigned long)events_since_warm(),
	           (unsigned long)(st == S_IDLE ? 0U : now_ms() - run_start_ms), bench_u64(a, bench_time_now64()));
}

static void log_resources(void)
{
	char a[21];
	uint64_t total = bench_time_now64() - idle_t0;
	uint32_t u_permille = (total == 0U) ? 0U : (uint32_t)(1000U - (uint64_t)idle_cyc * 1000U / total);
#ifdef BENCH_HOST
	uint32_t heap_min = 0U;
#else
	uint32_t heap_min = (uint32_t)xPortGetMinimumEverFreeHeapSize();
#endif
	bench_logf("RES cpu_permille=%lu heap_min=%lu total_cyc=%s\n", (unsigned long)u_permille,
	           (unsigned long)heap_min, bench_u64(a, total));
	for (uint32_t i = 0U; i < n_tasks; i++)
	{
#ifdef BENCH_HOST
		uint32_t hwm = 0U;
#else
		uint32_t hwm = (uint32_t)uxTaskGetStackHighWaterMark((TaskHandle_t)tasks[i].handle);
#endif
		bench_logf("RES task=%s stack_free_words=%lu\n", tasks[i].name, (unsigned long)hwm);
	}
}

/* -------------------------------------------------------------- run ---- */

static void run_begin(const bench_run_params_t *p)
{
	char a[21];
	run = *p;
	memset(n_req, 0, sizeof n_req);
	memset(n_pass, 0, sizeof n_pass);
	memset(n_fail, 0, sizeof n_fail);
	n_corrupt = n_late = ev_remote = 0U;
	late_head = late_tail = 0U;
	slave_req = slave_bad = 0U;
	cycle = 0U;
	stop_req = false;
	send_pending = false;
	bench_time_reset_buffer();
	bench_fault_events_reset();
	ev_base = 0U;

	bench_fault_cfg_t fc = {run.fault_mode, run.p_ppb, run.period, run.fault_dir, run.fault_seed};
	bench_fault_config(&fc);

	run_start_ms = now_ms();
	warm_end_ms = run_start_ms + run.warm_s * 1000U;
	warm = (run.warm_s != 0U);
	run_t0 = bench_time_now64();
	idle_cyc = 0U;
	idle_t0 = run_t0;
	last_stat_ms = run_start_ms;

	if (role == BENCH_ROLE_SLAVE)
	{
		bool id_ok = (run.identity == 0U) || (self_idx < BENCH_MAX_SLAVES && run.identity == bench_slave_identity[self_idx]);
		bench_logf("RUN_START exp=%s params=%s target=%s min_s=%lu max_s=%lu id_ok=%u t=%s\n", run.exp,
		           run.params[0] ? run.params : "-", run.target[0] ? run.target : "-", (unsigned long)run.min_s,
		           (unsigned long)run.max_s, id_ok ? 1U : 0U, bench_u64(a, run_t0));
		st = S_PAUSE;   /* slave: "running" */
		return;
	}

	bench_load_set(run.load_pct, run.load_prio);
	bench_fault_nrst_config(run.nrst_ms, run.nrst_mean_ms, run.nrst_seed, run_start_ms);
	BENCH_PROBE_HI(BENCH_PIN_RUN);
	bench_logf("RUN_START exp=%s params=%s target=%s min_s=%lu max_s=%lu p_ppb=%lu fseed=%lu t=%s\n", run.exp,
	           run.params[0] ? run.params : "-", run.target[0] ? run.target : "-", (unsigned long)run.min_s,
	           (unsigned long)run.max_s, (unsigned long)run.p_ppb, (unsigned long)run.fault_seed, bench_u64(a, run_t0));
	if (!warm)
	{
		bench_logf("WARMUP_END seq=%lu t=%s\n", (unsigned long)seq, bench_u64(a, run_t0));
	}
	cur_slave = 0U;
	while (cur_slave < BENCH_MAX_SLAVES && (run.slaves_mask & (1U << cur_slave)) == 0U)
	{
		cur_slave++;
	}
	st = S_SEND;
}

static void run_end(const char *reason)
{
	bench_fault_disable();
	if (role == BENCH_ROLE_MASTER)
	{
		bench_fault_nrst_release();
		bench_load_set(0U, run.load_prio);
	}
	end_reason = reason;
	st = S_ENDING;
}

/* Called every tick in S_ENDING: drains at most FLUSH_LINES_PER_TICK lines,
 * then writes RES and RUN_END. */
static void run_finish(void)
{
	char a[21];
	uint32_t n = bench_time_flush(FLUSH_LINES_PER_TICK);
	n += bench_fault_flush(FLUSH_LINES_PER_TICK);
	n += late_flush(FLUSH_LINES_PER_TICK);
	if (n != 0U)
	{
		return;
	}
	log_resources();
	if (role == BENCH_ROLE_MASTER)
	{
		bench_logf("RUN_END n=%lu ev=%lu reason=%s n0=%lu n1=%lu n2=%lu pass=%lu fail=%lu corrupt=%lu late=%lu "
		           "drop_s=%lu drop_e=%lu cycles=%lu t=%s\n",
		           (unsigned long)min_requests(), (unsigned long)events_since_warm(), end_reason,
		           (unsigned long)n_req[0], (unsigned long)n_req[1], (unsigned long)n_req[2],
		           (unsigned long)(n_pass[0] + n_pass[1] + n_pass[2]), (unsigned long)(n_fail[0] + n_fail[1] + n_fail[2]),
		           (unsigned long)n_corrupt, (unsigned long)n_late, (unsigned long)bench_time_dropped(),
		           (unsigned long)bench_fault_events_dropped(), (unsigned long)cycle, bench_u64(a, bench_time_now64()));
		BENCH_PROBE_LO(BENCH_PIN_RUN);
		BENCH_PROBE_LO(BENCH_PIN_RTT);
	}
	else
	{
		bench_logf("RUN_END n=%lu ev=%lu reason=%s reqbad=%lu drop_e=%lu t=%s\n", (unsigned long)slave_req,
		           (unsigned long)bench_fault_injected(), end_reason, (unsigned long)slave_bad,
		           (unsigned long)bench_fault_events_dropped(), bench_u64(a, bench_time_now64()));
	}
	st = S_IDLE;
}

void bench_app_command(const bench_cmd_t *cmd)
{
	switch (cmd->kind)
	{
	case BENCH_CMD_RUN:
		if (st != S_IDLE)
		{
			bench_logf("ERR busy\n");
		}
		else
		{
			run_begin(&cmd->run);
		}
		break;
	case BENCH_CMD_STOP:
		if (st == S_IDLE)
		{
			bench_logf("OK idle\n");
		}
		else if (st == S_ENDING)
		{
		}
		else if (role == BENCH_ROLE_SLAVE)
		{
			run_end("stop");
		}
		else
		{
			stop_req = true;
		}
		break;
	case BENCH_CMD_STATUS:
		log_status();
		break;
	case BENCH_CMD_CONFIG:
		bench_app_boot_header();
		break;
	case BENCH_CMD_EVREMOTE:
		ev_remote = cmd->value;
		break;
	case BENCH_CMD_RESET:
		if (st != S_IDLE)
		{
			bench_logf("ERR busy (STOP first)\n");
		}
		else
		{
			bench_logf("OK reset\n");
			reset_pending = true;
			reset_at_ms = now_ms() + BENCH_RESET_DELAY_MS;
		}
		break;
	case BENCH_CMD_INVALID:
		bench_logf("ERR %s\n", cmd->err);
		break;
	default:
		break;
	}
}

/* ----------------------------------------------------------- master ---- */

static void next_slave_or_pause(void)
{
	cur_slave++;
	while (cur_slave < BENCH_MAX_SLAVES && (run.slaves_mask & (1U << cur_slave)) == 0U)
	{
		cur_slave++;
	}
	if (cur_slave >= BENCH_MAX_SLAVES)
	{
		cycle++;
		pause_start_ms = now_ms();
		st = S_PAUSE;
		if (run.hold_every != 0U && (cycle % run.hold_every) == 0U)
		{
			bench_fault_hold_start(run.hold_ms, pause_start_ms);
		}
	}
	else
	{
		st = S_SEND;
	}
}

static void record(uint8_t status, uint32_t t_recv)
{
	bench_sample_t s = {seq, t_send, t_recv, (uint8_t)cur_slave, run.work, status};
	(void)bench_time_push(&s);
	n_req[cur_slave]++;
	if (status == BENCH_ST_PASS)
	{
		n_pass[cur_slave]++;
	}
	else
	{
		n_fail[cur_slave]++;
		if (status == BENCH_ST_CORRUPT)
		{
			n_corrupt++;
		}
	}
	seq++;
	send_pending = false;
	next_slave_or_pause();
}

static void late_response(uint32_t got)
{
	n_late++;
	if (late_head - late_tail < LATE_BUF)
	{
		late_buf[late_head % LATE_BUF].seq = got;
		late_buf[late_head % LATE_BUF].t = bench_cyc();
		late_buf[late_head % LATE_BUF].slave = (uint8_t)cur_slave;
		late_head++;
	}
}

static uint32_t late_flush(uint32_t max_lines)
{
	char a[21];
	uint32_t n = 0U;
	while (late_tail != late_head && n < max_lines)
	{
		const uint32_t i = late_tail % LATE_BUF;
		bench_logf("L %u %lu %s\n", (unsigned)late_buf[i].slave, (unsigned long)late_buf[i].seq,
		           bench_u64(a, bench_time_extend(late_buf[i].t)));
		late_tail++;
		n++;
	}
	return n;
}

static void master_send(void)
{
	uint16_t len;
	if (!send_pending)
	{
		/* responses that arrived after their request timed out */
		while (bench_transport_poll((uint8_t)cur_slave, resp_buf, sizeof resp_buf, &len) == 1)
		{
			uint32_t got = 0xFFFFFFFFUL;
			if (run.work == BENCH_W2 && len >= 4U)
			{
				got = (uint32_t)resp_buf[0] | ((uint32_t)resp_buf[1] << 8) | ((uint32_t)resp_buf[2] << 16) | ((uint32_t)resp_buf[3] << 24);
			}
			late_response(got);
		}
		if (run.work == BENCH_W2)
		{
			bench_w2_fill(seq, req_buf, BENCH_W2_LEN);
			len = BENCH_W2_LEN;
		}
		else
		{
			req_buf[0] = BENCH_W1_REQUEST;
			len = 1U;
		}
		send_ms = now_ms();
		t_send = bench_cyc();
		BENCH_PROBE_HI(BENCH_PIN_RTT);
		send_pending = true;
	}
	else
	{
		len = (run.work == BENCH_W2) ? BENCH_W2_LEN : 1U;
	}
	int r = bench_transport_send((uint8_t)cur_slave, req_buf, len);
	if (r == 0)
	{
		st = S_WAIT;
		return;
	}
	uint32_t timeout = (run.work == BENCH_W2) ? BENCH_W2_TIMEOUT_MS : BENCH_W1_TIMEOUT_MS;
	if (r < 0 || now_ms() - send_ms >= timeout)
	{
		uint32_t t = bench_cyc();
		BENCH_PROBE_LO(BENCH_PIN_RTT);
		record(r < 0 ? BENCH_ST_SEND_ERR : BENCH_ST_TIMEOUT, t);
	}
}

static void master_wait(void)
{
	uint16_t len = 0U;
	uint32_t timeout = (run.work == BENCH_W2) ? BENCH_W2_TIMEOUT_MS : BENCH_W1_TIMEOUT_MS;
	while (bench_transport_poll((uint8_t)cur_slave, resp_buf, sizeof resp_buf, &len) == 1)
	{
		uint32_t t_recv = bench_cyc();
		if (run.work == BENCH_W1)
		{
			BENCH_PROBE_LO(BENCH_PIN_RTT);
			bool ok = (len == 1U) && (resp_buf[0] == bench_slave_identity[cur_slave]);
			record(ok ? BENCH_ST_PASS : BENCH_ST_CORRUPT, t_recv);
			return;
		}
		/* W2: decide "earlier sequence number" from the 4-byte header only, so
		 * PE7 falls right after t_recv; the payload is compared afterwards. */
		uint32_t got = (len >= 4U) ? ((uint32_t)resp_buf[0] | ((uint32_t)resp_buf[1] << 8) |
		                              ((uint32_t)resp_buf[2] << 16) | ((uint32_t)resp_buf[3] << 24))
		                           : seq;
		if (len == BENCH_W2_LEN && got != seq && (int32_t)(seq - got) > 0)
		{
			if (bench_w2_check(got, resp_buf, len, NULL) == BENCH_W2_OK)
			{
				late_response(got);   /* intact old response: keep waiting for the current one */
				continue;
			}
			t_recv = bench_cyc();     /* corrupt: not part of the latency statistics */
			BENCH_PROBE_LO(BENCH_PIN_RTT);
			record(BENCH_ST_CORRUPT, t_recv);
			return;
		}
		BENCH_PROBE_LO(BENCH_PIN_RTT);
		bench_w2_result_t res = bench_w2_check(seq, resp_buf, len, NULL);
		record(res == BENCH_W2_OK ? BENCH_ST_PASS : BENCH_ST_CORRUPT, t_recv);
		return;
	}
	if (now_ms() - send_ms >= timeout)
	{
		uint32_t t = bench_cyc();
		BENCH_PROBE_LO(BENCH_PIN_RTT);
		bench_transport_abort((uint8_t)cur_slave);
		record(BENCH_ST_TIMEOUT, t);
	}
}

static void master_pause(void)
{
	char a[21];
	uint32_t now = now_ms();
	uint32_t flushed = bench_time_flush(FLUSH_LINES_PER_TICK);
	if (flushed < FLUSH_LINES_PER_TICK)
	{
		flushed += bench_fault_flush(FLUSH_LINES_PER_TICK - flushed);
	}
	if (flushed < FLUSH_LINES_PER_TICK)
	{
		flushed += late_flush(FLUSH_LINES_PER_TICK - flushed);
	}
	if (flushed != 0U || bench_fault_hold_active() || now - pause_start_ms < run.pause_ms)
	{
		return;
	}
	if (warm && (int32_t)(now - warm_end_ms) >= 0)
	{
		warm = false;
		memset(n_req, 0, sizeof n_req);
		memset(n_pass, 0, sizeof n_pass);
		memset(n_fail, 0, sizeof n_fail);
		n_corrupt = n_late = 0U;
		ev_base = events_local();
		ev_remote = 0U;
		bench_logf("WARMUP_END seq=%lu t=%s\n", (unsigned long)seq, bench_u64(a, bench_time_now64()));
	}
	if (cycle % BENCH_COUNTERS_EVERY == 0U)
	{
		char buf[120];
		buf[0] = '\0';
		(void)bench_transport_counters(buf, sizeof buf);
		bench_logf("C cycle=%lu %s inj=%lu bytes=%lu\n", (unsigned long)cycle, buf, (unsigned long)bench_fault_injected(),
		           (unsigned long)bench_fault_bytes());
	}
	uint32_t elapsed_s = warm ? 0U : (now - warm_end_ms) / 1000U;
	if (run.warm_s == 0U)
	{
		elapsed_s = (now - run_start_ms) / 1000U;
	}
	if (stop_req)
	{
		run_end("stop");
		return;
	}
	if (!warm)
	{
		bool target = (min_requests() >= run.target_n) && (events_since_warm() >= run.target_ev);
		if (target && elapsed_s >= run.min_s)
		{
			run_end("target");
			return;
		}
		if (elapsed_s >= run.max_s)
		{
			run_end("cap");
			return;
		}
	}
	cur_slave = 0U;
	while (cur_slave < BENCH_MAX_SLAVES && (run.slaves_mask & (1U << cur_slave)) == 0U)
	{
		cur_slave++;
	}
	st = S_SEND;
}

/* ------------------------------------------------------------ slave ---- */

static void slave_tick(void)
{
	uint16_t len = 0U;
	if (bench_transport_slave_poll(req_buf, sizeof req_buf, &len) != 1)
	{
		return;
	}
	slave_req++;
	if (len == 1U && req_buf[0] == BENCH_W1_REQUEST)
	{
		uint8_t id = (self_idx < BENCH_MAX_SLAVES) ? bench_slave_identity[self_idx] : 0U;
		(void)bench_transport_slave_reply(&id, 1U);
		return;
	}
	/* W2: the request carries its own sequence number; check it against itself */
	uint32_t got = 0U;
	if (len >= 4U)
	{
		got = (uint32_t)req_buf[0] | ((uint32_t)req_buf[1] << 8) | ((uint32_t)req_buf[2] << 16) | ((uint32_t)req_buf[3] << 24);
	}
	if (len != BENCH_W2_LEN || bench_w2_check(got, req_buf, len, NULL) != BENCH_W2_OK)
	{
		slave_bad++;
	}
	(void)bench_transport_slave_reply(req_buf, len);   /* echo, also when bad */
}

/* ------------------------------------------------------------- tick ---- */

static void app_tick(void);

/* PE15 (master): the whole test application, the same code for every stack,
 * so its CPU time can be told apart from the stack's (PE8/PE9/PE10). */
void bench_app_tick(void)
{
	if (role == BENCH_ROLE_MASTER)
	{
		BENCH_PROBE_HI(BENCH_PIN_TEST);
		app_tick();
		BENCH_PROBE_LO(BENCH_PIN_TEST);
	}
	else
	{
		app_tick();
	}
}

static void app_tick(void)
{
	static char line[160];
	(void)bench_time_now64();
	if (reset_pending && (int32_t)(now_ms() - reset_at_ms) >= 0)
	{
		reset_pending = false;
		bench_port_system_reset();
	}
	while (bench_cmd_get_line(line, sizeof line))
	{
		bench_cmd_t cmd;
		(void)bench_cmd_parse(line, &cmd);
		bench_app_command(&cmd);
	}

	if (st == S_ENDING)
	{
		run_finish();
	}

	if (role == BENCH_ROLE_SLAVE)
	{
		slave_tick();
		if (st == S_PAUSE)
		{
			(void)bench_fault_flush(2U);
			uint32_t now = now_ms();
			if (now - last_stat_ms >= 1000U)
			{
				last_stat_ms = now;
				bench_logf("STAT inj=%lu bytes=%lu req=%lu reqbad=%lu\n", (unsigned long)bench_fault_injected(),
				           (unsigned long)bench_fault_bytes(), (unsigned long)slave_req, (unsigned long)slave_bad);
			}
		}
		return;
	}

	bench_fault_tick(now_ms());
	switch (st)
	{
	case S_SEND:
		master_send();
		break;
	case S_WAIT:
		master_wait();
		break;
	case S_PAUSE:
		master_pause();
		break;
	default:
		break;
	}
}
