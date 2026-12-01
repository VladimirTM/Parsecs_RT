//! \file	PARSECS_Bench.h
//!
//! \brief	Hooks for the I2C stack comparison (bench/README.md)
//!
//! Without -DBENCH every hook is an empty macro, so a normal build compiles to
//! the same code as before. With -DBENCH (cmake -DBENCH=ON) the byte that Layer 1
//! is about to put on the bus goes through the common fault injector.

#ifndef PARSECS_BENCH_H
#define PARSECS_BENCH_H

#if defined(BENCH)
#include "bench_fault.h"
//! Protocol byte about to be sent by Layer 1 (never the dummy fill byte)
#define PARSECS_BENCH_TX(b)  bench_fault_tx_byte(b)
#else
#define PARSECS_BENCH_TX(b)  (b)
#endif

#endif
