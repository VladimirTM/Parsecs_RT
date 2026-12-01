/*
 * End-to-end host test of the PARSECS bench adapter (bench/parsecs/transport.c).
 *
 * The real PARSECS stack (Layer 2 to Layer 7, hot-plug, ARQ), the common bench
 * application and the adapter run in three processes: this file compiled with
 * -DSPI_MASTER is the master, compiled without it (PARSECS_SLAVE_INDEX 0 / 1)
 * the comm and mobility boards. Layer 1 is a stand-in with the I2C contract:
 * one master tick = one round (write 1 byte + read 1 byte) with the polled
 * slave over a socketpair, the slave's 1 ms job runs once per master tick, the
 * bytes go through PARSECS_BENCH_TX (the common fault injector) on both sides,
 * as in PARSECS_Layer1.c. Time is the master tick (1 ms).
 *
 * The master runs a list of bench commands (W1, W2, Bernoulli and periodic
 * faults on both directions, bus holds) and checks every RUN_END: target
 * reached, no corrupt or late response, no frame refused by the stack, and
 * (main, with hot-plug) every FAIL explained by a LINK_DOWN of the stack
 * (3 retransmissions used up). On 584d904 (E1-HP build) requests are also
 * lost under injected errors without a LINK_DOWN; the test only reports it.
 */

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include "PARSECS_LowLevelTask.h"
#include "PARSECS_HighLevelTask.h"
#include "PARSECS_Protocol_Interface.h"
#include "PARSECS_LowLevelAPI.h"
#include "PARSECS_Layer1.h"
#include "PARSECS_Port.h"
#include "PARSECS_Bench.h"
#include "bench_app.h"
#include "bench_cmd.h"
#include "bench_host_port.h"
#include "bench_parsecs.h"

enum { M_TICK = 0, M_ROUND = 1, M_PROBE = 2, M_CMD = 3, M_QUIT = 4 };

extern char host_log[];
extern size_t host_log_len;
extern FILE *host_log_file;

static FILE *stack_log;

void LOG_SERIAL(const char *format, ...)
{
	va_list ap;
	if (stack_log == NULL)
	{
		return;
	}
	va_start(ap, format);
	vfprintf(stack_log, format, ap);
	va_end(ap);
}

static void io(int fd, void *buf, size_t n, int wr)
{
	uint8_t *p = buf;
	while (n > 0U)
	{
		ssize_t r = wr ? write(fd, p, n) : read(fd, p, n);
		if (r <= 0)
		{
			if (r < 0 && errno == EINTR) continue;
			fprintf(stderr, "e2e: pipe closed\n");
			exit(3);
		}
		p += r;
		n -= (size_t)r;
	}
}

static void set_time(uint32_t ms)
{
	bench_host_ms = ms;
	bench_host_cyc = ms * 168000U;
}

static void job(void)
{
	bench_parsecs_tick();
	PARSECS_LowLevelTask();
	bench_host_cyc += 2000U;
	PARSECS_Protocol_Interface_Task();
	bench_host_cyc += 2000U;
	bench_app_tick();
}

/* =============================================================== slave === */
#ifndef SPI_MASTER

void PARSECS_Layer1_Init(void) {}
void PARSECS_LAYER1(SLAVE *slave) { (void)slave; }

/* One round seen from the slave: the master's byte goes into the RX ring
 * (dummy bytes too, as with I2C), the slave clocks out its next TX byte. */
static uint8_t exchange(uint8_t in)
{
	SLAVE *s = &slaves[0];
	uint8_t out = 0x00U;
	if (!PARSECS_RingEmpty(&s->l1_buffer_tx))
	{
		out = PARSECS_BENCH_TX(PARSECS_RingPeekOne(&s->l1_buffer_tx));
		PARSECS_RingAdvanceRead(&s->l1_buffer_tx, 1U);
	}
	if (!PARSECS_RingFull(&s->l1_buffer_rx))
	{
		PARSECS_RingWriteOne(&s->l1_buffer_rx, in);
	}
	s->l1_rounds++;
	return out;
}

int main(int argc, char **argv)
{
	int fd;
	uint32_t ms = 0U;
	if (argc < 3)
	{
		return 2;
	}
	fd = atoi(argv[1]);
	host_log_file = fopen(argv[2], "w");
	PARSECS_LowLevelTaskInit();
	PARSECS_Protocol_Interface_Task_Init();
	bench_parsecs_init();
	for (;;)
	{
		uint8_t m[2], out = 0U;
		io(fd, m, 2U, 0);
		if (m[0] == M_QUIT)
		{
			break;
		}
		if (m[0] == M_CMD)
		{
			char text[160];
			io(fd, text, m[1], 0);
			bench_cmd_rx((uint8_t *)text, m[1]);
			continue;
		}
		if (m[0] == M_ROUND || m[0] == M_PROBE)
		{
			out = exchange(m[1]);
		}
		io(fd, &out, 1U, 1);
		set_time(++ms);
		job();
	}
	fclose(host_log_file);
	return 0;
}

/* ============================================================== master === */
#else

#define NPROC 2
static int fds[NPROC];
static pid_t pids[NPROC];
static bool sent[NPROC];
static bool held;
static uint32_t rounds_held;

static uint8_t xfer(int p, uint8_t kind, uint8_t b)
{
	uint8_t m[2] = {kind, b}, r = 0U;
	io(fds[p], m, 2U, 1);
	io(fds[p], &r, 1U, 0);
	sent[p] = true;
	return r;
}

static int proc_of(SLAVE *s)
{
	long i = s - slaves;
	return (i >= 0 && i < NPROC) ? (int)i : -1;
}

/* main @ 584d904 (E1-HP build) has no hot-plug: no streaks, no probes. */
#if __has_include("PARSECS_HotPlug.h")
#define E2E_HOTPLUG 1
static void hp_ok(SLAVE *s) { s->hp_fail_streak = 0U; if (s->hp_ok_streak < 255U) s->hp_ok_streak++; }
static void hp_nack(SLAVE *s) { s->hp_ok_streak = 0U; if (s->hp_fail_streak < 255U) s->hp_fail_streak++; }
#else
static void hp_ok(SLAVE *s) { (void)s; }
static void hp_nack(SLAVE *s) { (void)s; }
#endif

void PARSECS_Layer1_Init(void) {}

void PARSECS_LAYER1(SLAVE *s)
{
	int p = proc_of(s);
	bool have_tx = !PARSECS_RingEmpty(&s->l1_buffer_tx);
	uint8_t in;
	if (held)
	{
		rounds_held++;
		return;
	}
	if (!have_tx && PARSECS_RingFull(&s->l1_buffer_rx))
	{
		return;
	}
	s->l1_rounds++;
	if (p < 0 || sent[p])
	{
		hp_nack(s);   /* address NACK: the TX byte stays queued */
		return;
	}
	in = xfer(p, M_ROUND, have_tx ? PARSECS_BENCH_TX(PARSECS_RingPeekOne(&s->l1_buffer_tx)) : 0x00U);
	if (have_tx)
	{
		PARSECS_RingAdvanceRead(&s->l1_buffer_tx, 1U);
	}
	if (!PARSECS_RingFull(&s->l1_buffer_rx))
	{
		PARSECS_RingWriteOne(&s->l1_buffer_rx, in);
	}
	hp_ok(s);
}

void PARSECS_LAYER1_Probe(SLAVE *s)
{
	int p = proc_of(s);
	if (held)
	{
		return;
	}
	if (p < 0 || sent[p])
	{
		hp_nack(s);
		return;
	}
	(void)xfer(p, M_PROBE, 0x00U);
	hp_ok(s);
}

bool PARSECS_Layer1_HoldLinesLow(void) { held = true; return true; }
void PARSECS_Layer1_ReleaseLines(void) { held = false; }

static void to_slaves(const char *line)
{
	size_t n = strlen(line);
	for (int p = 0; p < NPROC; p++)
	{
		uint8_t m[2] = {M_CMD, (uint8_t)n};
		io(fds[p], m, 2U, 1);
		io(fds[p], (void *)line, n, 1);
	}
}

static uint32_t now;

static void step(void)
{
	set_time(++now);
	memset(sent, 0, sizeof sent);
	job();
	for (int p = 0; p < NPROC; p++)
	{
		if (!sent[p])
		{
			(void)xfer(p, M_TICK, 0U);
		}
	}
}

static const char *find_after(size_t from, const char *what)
{
	const char *s = strstr(host_log + from, what);
	return s;
}

static long field(const char *line, const char *key)
{
	char k[32];
	const char *s;
	snprintf(k, sizeof k, " %s=", key);
	s = strstr(line, k);
	return (s == NULL) ? -1 : strtol(s + strlen(k), NULL, 10);
}

static int failures, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; printf("    FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

typedef struct
{
	const char *name;
	const char *master;    /* RUN line for the master */
	const char *slave;     /* RUN line for both slaves, or NULL */
	uint32_t max_ms;
	long min_ev;
	bool expect_retx;
} scen_t;

static void counters(char *buf, size_t n) { (void)bench_transport_counters(buf, n); }

/* "ldown=a,b,c" -> a+b+c */
static long ldown_sum(const char *c)
{
	const char *s = strstr(c, "ldown=");
	long sum = 0;
	if (s == NULL)
	{
		return 0;
	}
	s += 6;
	for (int i = 0; i < 3; i++)
	{
		char *e;
		sum += strtol(s, &e, 10);
		if (*e != ',')
		{
			break;
		}
		s = e + 1;
	}
	return sum;
}

static void run(const scen_t *sc)
{
	size_t from = host_log_len;
	uint32_t t0 = now;
	char c0[128], c1[128];
	const char *end;
	counters(c0, sizeof c0);
	if (sc->slave != NULL)
	{
		to_slaves(sc->slave);
	}
	bench_cmd_rx((const uint8_t *)sc->master, (uint32_t)strlen(sc->master));
	while ((end = find_after(from, "RUN_END")) == NULL && now - t0 < sc->max_ms)
	{
		step();
	}
	if (sc->slave != NULL)
	{
		to_slaves("STOP\n");
	}
	for (int i = 0; i < 50; i++)
	{
		step();
	}
	counters(c1, sizeof c1);
	printf("  %-34s %6.1f s  %s\n", sc->name, (now - t0) / 1000.0, end ? "" : "(no RUN_END)");
	CHECK(end != NULL, "%s: no RUN_END after %u ms", sc->name, (unsigned)sc->max_ms);
	if (end == NULL)
	{
		return;
	}
	char line[400];
	size_t k = strcspn(end, "\n");
	snprintf(line, sizeof line, "%.*s", (int)k, end);
	printf("    %s\n    counters before: %s\n    counters after:  %s\n", line, c0, c1);
	long n0 = field(line, "n0"), n1 = field(line, "n1"), pass = field(line, "pass");
	CHECK(strstr(line, "reason=target") != NULL, "%s: not stopped by its target", sc->name);
	/* A request is lost only when its link went down (ARQ_MAX_RETRIES used up):
	 * every FAIL must match a LINK_DOWN event of the stack. */
	long fail = field(line, "fail"), ldown = ldown_sum(c1) - ldown_sum(c0);
	CHECK(pass + fail == n0 + n1 && pass > 0, "%s: pass=%ld fail=%ld of %ld", sc->name, pass, fail, n0 + n1);
	if (fail > 0)
	{
		printf("    %ld FAIL, %ld LINK_DOWN events\n", fail, ldown);
	}
#ifdef E2E_HOTPLUG
	CHECK(fail <= ldown, "%s: fail=%ld but only %ld LINK_DOWN events", sc->name, fail, ldown);
#endif
	CHECK(field(line, "corrupt") == 0, "%s: corrupt", sc->name);
	CHECK(field(line, "late") == 0, "%s: late", sc->name);
	CHECK(field(line, "ev") >= sc->min_ev, "%s: ev=%ld < %ld", sc->name, field(line, "ev"), sc->min_ev);
	CHECK(strcmp(c0, c1) != 0 || !sc->expect_retx, "%s: no retransmission seen", sc->name);
	CHECK(strstr(c1, "l7err=0 unexp=0") != NULL, "%s: frames rejected: %s", sc->name, c1);
	CHECK(!held, "%s: bus still held", sc->name);
}

int main(int argc, char **argv)
{
	if (argc < 4)
	{
		fprintf(stderr, "usage: e2e_master <slave0> <slave1> <outdir>\n");
		return 2;
	}
	char path[512];
	for (int p = 0; p < NPROC; p++)
	{
		int sv[2];
		if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0)
		{
			perror("socketpair");
			return 2;
		}
		pids[p] = fork();
		if (pids[p] == 0)
		{
			char fdtxt[16];
			close(sv[0]);
			snprintf(fdtxt, sizeof fdtxt, "%d", sv[1]);
			snprintf(path, sizeof path, "%s/%s.log", argv[3], p == 0 ? "comm" : "mobility");
			execl(argv[1 + p], argv[1 + p], fdtxt, path, (char *)NULL);
			_exit(127);
		}
		close(sv[1]);
		fds[p] = sv[0];
	}
	snprintf(path, sizeof path, "%s/master.log", argv[3]);
	host_log_file = fopen(path, "w");
	snprintf(path, sizeof path, "%s/stack_master.log", argv[3]);
	stack_log = fopen(path, "w");

	PARSECS_LowLevelTaskInit();
	PARSECS_Protocol_Interface_Task_Init();
	bench_parsecs_init();
	for (int i = 0; i < 1500; i++)    /* boards found, link reset, both ACTIVE */
	{
		step();
	}
	char c[128];
	counters(c, sizeof c);
	printf("after boot: %s\n", c);
#ifdef E2E_HOTPLUG
	CHECK(strstr(c, "hp=VV") != NULL, "comm and mobility not ACTIVE after 1.5 s: %s", c);
#else
	CHECK(strstr(c, "link=UU") != NULL, "links not up after 1.5 s: %s", c);
#endif

	static const scen_t sc[] = {
		{"T0  W1 x50", "RUN T0 w=1,warm=0 n=50 0 600\n", NULL, 60000, 0, false},
		{"T0W2 W2 x3", "RUN T0W2 w=2,warm=0 n=3 0 600\n", NULL, 90000, 0, false},
		{"E3b W1 bern 1e-2 both", "RUN E3b w=1,fm=bern,p=1e-2,fdir=both,fseed=11,warm=0 n=100,ev=30 0 900\n",
		 "RUN E3b w=1,fm=bern,p=1e-2,fdir=both,fseed=12,warm=0 - 0 900\n", 300000, 30, true},
		{"E3c W1 periodic 97 both", "RUN E3c w=1,fm=per,n=97,fdir=both,warm=0 n=60,ev=10 0 900\n",
		 "RUN E3c w=1,fm=per,n=97,fdir=both,warm=0 - 0 900\n", 300000, 10, true},
		{"E3d W2 bern 1e-3 both", "RUN E3d w=2,fm=bern,p=1e-3,fdir=both,fseed=13,warm=0 n=3 0 900\n",
		 "RUN E3d w=2,fm=bern,p=1e-3,fdir=both,fseed=14,warm=0 - 0 900\n", 300000, 0, false},
		{"E4a W1 hold 100 ms every 5th", "RUN E4a w=1,hold=100,hold_every=5,warm=0 n=30,ev=5 0 900\n", NULL,
		 120000, 5, false},
	};
	for (size_t i = 0; i < sizeof sc / sizeof sc[0]; i++)
	{
		run(&sc[i]);
	}
	CHECK(rounds_held > 0U, "hold never reached Layer 1");
	printf("rounds skipped while the bus was held: %u\n", (unsigned)rounds_held);

	for (int p = 0; p < NPROC; p++)
	{
		uint8_t m[2] = {M_QUIT, 0};
		io(fds[p], m, 2U, 1);
		waitpid(pids[p], NULL, 0);
	}
	fclose(host_log_file);
	fclose(stack_log);
	printf("%d checks, %d failures\n", checks, failures);
	return failures == 0 ? 0 : 1;
}
#endif
