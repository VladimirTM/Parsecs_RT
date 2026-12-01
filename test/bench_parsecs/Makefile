# End-to-end host test of the PARSECS bench adapter. Run from this directory: make run
CC     ?= gcc
ROOT   := ../..
COMMON := $(ROOT)/bench/common
CFLAGS := -std=gnu11 -Wall -Wextra -Wno-unused-parameter -Wno-format -O1 -DBENCH -DBENCH_HOST \
          -I../arq/stubs -I../bench/stubs -I$(COMMON) -I$(ROOT)/bench/parsecs \
          -I$(ROOT)/PARSECS -I$(ROOT)/ringbuffer -I$(ROOT)/berlib/src/berc

STACK := $(ROOT)/PARSECS/PARSECS_Data.c $(ROOT)/PARSECS/PARSECS_Layer2.c $(ROOT)/PARSECS/PARSECS_Layer3.c \
         $(ROOT)/PARSECS/PARSECS_LowLevelAPI.c $(ROOT)/PARSECS/PARSECS_LowLevelTask.c \
         $(ROOT)/PARSECS/PARSECS_HighLevelTask.c $(ROOT)/PARSECS/PARSECS_Protocol.c \
         $(ROOT)/PARSECS/PARSECS_Protocol_Interface.c $(ROOT)/PARSECS/crc16.c \
         $(ROOT)/ringbuffer/ringbuf.c $(ROOT)/berlib/src/berc/ber.c
BENCH  := $(COMMON)/bench_app.c $(COMMON)/bench_cmd.c $(COMMON)/bench_fault.c $(COMMON)/bench_load.c \
          $(COMMON)/bench_log.c $(COMMON)/bench_probe.c $(COMMON)/bench_time.c ../bench/host_port.c \
          $(ROOT)/bench/parsecs/transport.c
DEPS   := e2e.c $(STACK) $(BENCH) $(wildcard $(COMMON)/*.h $(ROOT)/PARSECS/*.h $(ROOT)/bench/parsecs/*.h)

all: e2e_master e2e_comm e2e_mobility

e2e_master: $(DEPS)
	$(CC) $(CFLAGS) -DSPI_MASTER -o $@ e2e.c $(STACK) $(wildcard $(ROOT)/PARSECS/PARSECS_HotPlug.c) $(BENCH)

e2e_%: $(DEPS)
	$(CC) $(CFLAGS) -I$(ROOT)/PARSECS_RT_slave/Application -DPARSECS_SLAVE_INDEX=$(if $(filter comm,$*),0,1) \
	      -o $@ e2e.c $(STACK) $(BENCH)

run: all
	mkdir -p out
	./e2e_master ./e2e_comm ./e2e_mobility out

clean:
	rm -rf e2e_master e2e_comm e2e_mobility out

.PHONY: all run clean
