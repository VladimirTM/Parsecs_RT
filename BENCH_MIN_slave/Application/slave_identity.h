#ifndef SLAVE_IDENTITY_H
#define SLAVE_IDENTITY_H

/* Bench slave identity (replaces the PARSECS file of the same name, which
 * Core/Src/i2c.c includes for the own address). One image per board, from
 * CMake: -DBENCH_SLAVE_INDEX=0 comm (0x08), 1 mobility (0x09), 2 pm (0x0A),
 * the addresses of plan 3.1. */
#ifndef BENCH_SLAVE_INDEX
#error "BENCH_SLAVE_INDEX (0 comm, 1 mobility, 2 pm) must be set"
#endif
#if BENCH_SLAVE_INDEX < 0 || BENCH_SLAVE_INDEX > 2
#error "BENCH_SLAVE_INDEX must be 0, 1 or 2"
#endif

#define PARSECS_SLAVE_I2C_ADDR_7BIT (0x08U + (BENCH_SLAVE_INDEX))

#endif
