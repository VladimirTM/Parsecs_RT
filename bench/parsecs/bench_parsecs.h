#ifndef BENCH_PARSECS_H
#define BENCH_PARSECS_H

/* PARSECS adapter of the comparison bench (plan, phase 2). Compiled only in
 * the bench build (cmake -DBENCH=ON, see bench/parsecs/bench.cmake).
 *
 * myTestTask in bench mode:
 *     bench_parsecs_init();                  once, before the loop
 *     for (;;) {
 *         bench_parsecs_tick();              bus hold follow-up, pending slave reply
 *         PARSECS_LowLevelTask();            PE8
 *         PARSECS_Protocol_Interface_Task(); PE10
 *         bench_app_tick();                  replaces MyDemoTask()
 *         osDelay(1);
 *     }
 */

void bench_parsecs_init(void);
void bench_parsecs_tick(void);

#endif
