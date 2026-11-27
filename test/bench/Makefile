# Host tests of bench/common. Run from this directory: make run
CC     ?= gcc
ROOT   := ../..
COMMON := $(ROOT)/bench/common
CFLAGS := -std=c99 -Wall -Wextra -Werror -O1 -DBENCH -DBENCH_HOST -Istubs -I$(COMMON)

LIB := $(COMMON)/bench_app.c $(COMMON)/bench_cmd.c $(COMMON)/bench_fault.c \
       $(COMMON)/bench_load.c $(COMMON)/bench_log.c $(COMMON)/bench_probe.c \
       $(COMMON)/bench_time.c host_port.c

all: test_bench test_bytepipe

test_bench: test_bench.c $(LIB) $(wildcard $(COMMON)/*.h)
	$(CC) $(CFLAGS) -o $@ test_bench.c $(LIB) -lm

# One master and two slave instances of i2c_bytepipe.c, with renamed symbols.
bp_%.o: $(COMMON)/i2c_bytepipe.c $(COMMON)/i2c_bytepipe.h bp_rename.h
	$(CC) $(CFLAGS) -DBP_PREFIX=$*_ -include bp_rename.h -c -o $@ $<

test_bytepipe: test_bytepipe.c bp_m.o bp_s0.o bp_s1.o $(COMMON)/bench_fault.c $(COMMON)/bench_log.c \
               $(COMMON)/bench_time.c host_port.c bp_transport_stub.c
	$(CC) $(CFLAGS) -o $@ test_bytepipe.c bp_m.o bp_s0.o bp_s1.o $(COMMON)/bench_fault.c \
	      $(COMMON)/bench_log.c $(COMMON)/bench_time.c host_port.c bp_transport_stub.c

run: all
	mkdir -p out
	./test_bench
	./test_bytepipe

# Syntax check of the target-only code against the STM32/FreeRTOS headers of
# the master project (no ARM toolchain needed).
MP := $(ROOT)/PARSECS_RT_master
TINC := -I$(COMMON) -I$(ROOT)/PARSECS -isystem syntax_stubs -isystem $(MP)/Core/Inc \
        -isystem $(MP)/Drivers/STM32F4xx_HAL_Driver/Inc \
        -isystem $(MP)/Drivers/CMSIS/Device/ST/STM32F4xx/Include -isystem $(MP)/Drivers/CMSIS/Include \
        -isystem $(MP)/Middlewares/Third_Party/FreeRTOS/Source/include \
        -isystem $(MP)/Middlewares/Third_Party/FreeRTOS/Source/CMSIS_RTOS_V2 \
        -isystem $(MP)/Middlewares/Third_Party/FreeRTOS/Source/portable/GCC/ARM_CM4F
syntax:
	for f in $(COMMON)/*.c; do \
	  $(CC) -std=c11 -fsyntax-only -Wall -Wextra -Werror -Wno-int-to-pointer-cast -Wno-pointer-to-int-cast -DBENCH -DUSE_HAL_DRIVER -DSTM32F407xx $(TINC) $$f || exit 1; \
	done
	@echo "syntax OK"

clean:
	rm -rf test_bench test_bytepipe bp_*.o out

.PHONY: all run syntax clean
