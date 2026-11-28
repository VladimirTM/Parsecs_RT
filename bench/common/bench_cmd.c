#include "bench_cmd.h"
#include "bench_config.h"
#include "bench_fault.h"
#include "bench_port.h"

#include <string.h>

#define RX_RING 256U
static uint8_t rx_ring[RX_RING];
static volatile uint32_t rx_head, rx_tail;

void bench_cmd_rx(const uint8_t *buf, uint32_t len)
{
	for (uint32_t i = 0U; i < len; i++)
	{
		if (rx_head - rx_tail < RX_RING)
		{
			rx_ring[rx_head % RX_RING] = buf[i];
			rx_head++;
		}
	}
}

bool bench_cmd_get_line(char *line, size_t cap)
{
	static char acc[160];
	static size_t n;
	static bool overflow;
	while (rx_tail != rx_head)
	{
		char c = (char)rx_ring[rx_tail % RX_RING];
		rx_tail++;
		if (c == '\n' || c == '\r')
		{
			if (n == 0U && !overflow)
			{
				continue;
			}
			bool ok = !overflow && n < cap;
			if (ok)
			{
				memcpy(line, acc, n);
				line[n] = '\0';
			}
			else if (cap > 0U)
			{
				strncpy(line, "OVERFLOW", cap - 1U);
				line[cap - 1U] = '\0';
			}
			n = 0U;
			overflow = false;
			return true;
		}
		if (n < sizeof acc - 1U)
		{
			acc[n++] = c;
		}
		else
		{
			overflow = true;
		}
	}
	return false;
}

void bench_run_params_default(bench_run_params_t *p)
{
	memset(p, 0, sizeof *p);
	p->work = BENCH_W1;
	p->slaves_mask = 0x3U;
	p->pause_ms = BENCH_PAUSE_MS;
	p->fault_mode = BENCH_FAULT_NONE;
	p->period = 97U;
	p->fault_dir = BENCH_DIR_BOTH;
	p->fault_seed = 1U;
	p->nrst_seed = 1U;
	p->load_prio = BENCH_LOAD_PRIO_DEFAULT;
	p->warm_s = 30U;
	p->max_s = 1200U;
}

static bool parse_u32(const char *s, size_t len, uint32_t *out)
{
	uint64_t v = 0U;
	if (len == 0U || len > 10U) return false;
	for (size_t i = 0; i < len; i++)
	{
		if (s[i] < '0' || s[i] > '9') return false;
		v = v * 10U + (uint64_t)(s[i] - '0');
	}
	if (v > 0xFFFFFFFFULL) return false;
	*out = (uint32_t)v;
	return true;
}

static bool parse_i32(const char *s, size_t len, int32_t *out)
{
	bool neg = (len > 0U && s[0] == '-');
	uint32_t v;
	if (!parse_u32(s + (neg ? 1 : 0), len - (neg ? 1U : 0U), &v) || v > 0x7FFFFFFFUL) return false;
	*out = neg ? -(int32_t)v : (int32_t)v;
	return true;
}

static bool eq(const char *s, size_t len, const char *lit)
{
	return strlen(lit) == len && memcmp(s, lit, len) == 0;
}

static bool set_err(bench_cmd_t *o, const char *msg, const char *tok, size_t len)
{
	size_t m = strlen(msg);
	if (m > sizeof o->err - 1U) m = sizeof o->err - 1U;
	memcpy(o->err, msg, m);
	size_t room = sizeof o->err - 1U - m;
	if (len > room) len = room;
	memcpy(o->err + m, tok, len);
	o->err[m + len] = '\0';
	return false;
}

static bool apply_kv(bench_cmd_t *o, const char *k, size_t kl, const char *v, size_t vl, bool is_target)
{
	bench_run_params_t *p = &o->run;
	uint32_t u = 0U;
	if (is_target)
	{
		if (eq(k, kl, "n") && parse_u32(v, vl, &u)) { p->target_n = u; return true; }
		if (eq(k, kl, "ev") && parse_u32(v, vl, &u)) { p->target_ev = u; return true; }
		return set_err(o, "bad target ", k, kl);
	}
	if (eq(k, kl, "w"))
	{
		if (parse_u32(v, vl, &u) && (u == BENCH_W1 || u == BENCH_W2)) { p->work = (uint8_t)u; return true; }
	}
	else if (eq(k, kl, "slaves"))
	{
		if (parse_u32(v, vl, &u) && u >= 1U && u <= 7U) { p->slaves_mask = (uint8_t)u; return true; }
	}
	else if (eq(k, kl, "pause"))
	{
		if (parse_u32(v, vl, &u) && u <= 60000U) { p->pause_ms = (uint16_t)u; return true; }
	}
	else if (eq(k, kl, "fm"))
	{
		if (eq(v, vl, "none")) { p->fault_mode = BENCH_FAULT_NONE; return true; }
		if (eq(v, vl, "bern")) { p->fault_mode = BENCH_FAULT_BERNOULLI; return true; }
		if (eq(v, vl, "per")) { p->fault_mode = BENCH_FAULT_PERIODIC; return true; }
	}
	else if (eq(k, kl, "p"))
	{
		char tmp[24];
		if (vl < sizeof tmp)
		{
			memcpy(tmp, v, vl);
			tmp[vl] = '\0';
			if (bench_parse_ppb(tmp, &p->p_ppb)) return true;
		}
	}
	else if (eq(k, kl, "n"))
	{
		if (parse_u32(v, vl, &u) && u >= 1U) { p->period = u; return true; }
	}
	else if (eq(k, kl, "fdir"))
	{
		if (eq(v, vl, "m")) { p->fault_dir = BENCH_DIR_MASTER_TX; return true; }
		if (eq(v, vl, "s")) { p->fault_dir = BENCH_DIR_SLAVE_TX; return true; }
		if (eq(v, vl, "both")) { p->fault_dir = BENCH_DIR_BOTH; return true; }
	}
	else if (eq(k, kl, "fseed")) { if (parse_u32(v, vl, &p->fault_seed)) return true; }
	else if (eq(k, kl, "hold")) { if (parse_u32(v, vl, &p->hold_ms)) return true; }
	else if (eq(k, kl, "hold_every")) { if (parse_u32(v, vl, &p->hold_every)) return true; }
	else if (eq(k, kl, "nrst")) { if (parse_u32(v, vl, &p->nrst_ms)) return true; }
	else if (eq(k, kl, "nrst_mean")) { if (parse_u32(v, vl, &p->nrst_mean_ms)) return true; }
	else if (eq(k, kl, "nrst_seed")) { if (parse_u32(v, vl, &p->nrst_seed)) return true; }
	else if (eq(k, kl, "load"))
	{
		if (parse_u32(v, vl, &u) && u <= 100U) { p->load_pct = (uint8_t)u; return true; }
	}
	else if (eq(k, kl, "lprio")) { if (parse_i32(v, vl, &p->load_prio)) return true; }
	else if (eq(k, kl, "warm")) { if (parse_u32(v, vl, &p->warm_s)) return true; }
	else if (eq(k, kl, "id"))
	{
		if (parse_u32(v, vl, &u) && u <= 255U) { p->identity = (uint8_t)u; return true; }
	}
	else
	{
		return set_err(o, "unknown key ", k, kl);
	}
	return set_err(o, "bad value ", k, kl);
}

static bool parse_kv_list(bench_cmd_t *o, const char *s, size_t len, bool is_target)
{
	if (len == 1U && s[0] == '-') return true;
	size_t i = 0U;
	while (i < len)
	{
		size_t start = i;
		while (i < len && s[i] != ',') i++;
		const char *item = s + start;
		size_t il = i - start;
		const char *eqp = memchr(item, '=', il);
		if (il == 0U || eqp == NULL) return set_err(o, "bad item ", item, il);
		size_t kl = (size_t)(eqp - item);
		if (!apply_kv(o, item, kl, eqp + 1, il - kl - 1U, is_target)) return false;
		i++;
	}
	return true;
}

/* Splits into at most 8 whitespace-separated tokens. */
static int tokenize(const char *line, const char *tok[], size_t tl[], int max)
{
	int n = 0;
	const char *s = line;
	while (*s != '\0')
	{
		while (*s == ' ' || *s == '\t') s++;
		if (*s == '\0') break;
		if (n == max) return max + 1;
		tok[n] = s;
		while (*s != '\0' && *s != ' ' && *s != '\t') s++;
		tl[n] = (size_t)(s - tok[n]);
		n++;
	}
	return n;
}

bench_cmd_kind_t bench_cmd_parse(const char *line, bench_cmd_t *out)
{
	const char *tok[8];
	size_t tl[8];
	memset(out, 0, sizeof *out);
	bench_run_params_default(&out->run);
	int n = tokenize(line, tok, tl, 8);
	if (n == 0)
	{
		out->kind = BENCH_CMD_NONE;
		return out->kind;
	}
	out->kind = BENCH_CMD_INVALID;
	if (eq(tok[0], tl[0], "STOP") && n == 1) out->kind = BENCH_CMD_STOP;
	else if (eq(tok[0], tl[0], "STATUS") && n == 1) out->kind = BENCH_CMD_STATUS;
	else if (eq(tok[0], tl[0], "CONFIG?") && n == 1) out->kind = BENCH_CMD_CONFIG;
	else if (eq(tok[0], tl[0], "RESET") && n == 1) out->kind = BENCH_CMD_RESET;
	else if (eq(tok[0], tl[0], "EVREMOTE"))
	{
		if (n == 2 && parse_u32(tok[1], tl[1], &out->value)) out->kind = BENCH_CMD_EVREMOTE;
		else (void)set_err(out, "usage: EVREMOTE <n>", "", 0U);
	}
	else if (eq(tok[0], tl[0], "RUN"))
	{
		bench_run_params_t *p = &out->run;
		if (n != 6)
		{
			(void)set_err(out, "usage: RUN exp params target min_s max_s", "", 0U);
		}
		else if (tl[1] >= sizeof p->exp || tl[2] >= sizeof p->params || tl[3] >= sizeof p->target)
		{
			(void)set_err(out, "token too long", "", 0U);
		}
		else if (!parse_u32(tok[4], tl[4], &p->min_s) || !parse_u32(tok[5], tl[5], &p->max_s) || p->max_s < p->min_s || p->max_s == 0U)
		{
			(void)set_err(out, "bad min_s/max_s", "", 0U);
		}
		else if (parse_kv_list(out, tok[2], tl[2], false) && parse_kv_list(out, tok[3], tl[3], true))
		{
			memcpy(p->exp, tok[1], tl[1]);
			memcpy(p->params, tok[2], tl[2]);
			memcpy(p->target, tok[3], tl[3]);
			out->kind = BENCH_CMD_RUN;
		}
	}
	else
	{
		(void)set_err(out, "unknown command ", tok[0], tl[0]);
	}
	return out->kind;
}
