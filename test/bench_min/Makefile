# Host tests of the MIN adapter (bench/min). Run from this directory: make run
# One binary per configuration (C0, C1, C1K1); each links one master and two
# slave nodes with renamed symbols (node_rename.h) over a simulated channel.
CC     ?= gcc
ROOT   := ../..
COMMON := $(ROOT)/bench/common
BMIN   := $(ROOT)/bench/min
MINSRC := $(ROOT)/third_party/min/target
CONFIGS := C0 C1 C1K1

BASE   := -std=c99 -O1 -DBENCH -DBENCH_HOST -DMIN_DEBUG_PRINTING -I../bench/stubs -I../bench -I. \
          -I$(COMMON) -I$(BMIN) -I$(MINSRC)
CFLAGS := $(BASE) -Wall -Wextra -Werror
# min.c is third-party: built with its own warnings, never edited
MINFLAGS := $(BASE) -Wall

ADAPTER := $(BMIN)/transport.c $(BMIN)/min_inst.c $(BMIN)/i2c/min_chan.c $(BMIN)/port/min_port.c
HDRS := $(wildcard $(BMIN)/*.h $(BMIN)/config/*.h $(COMMON)/*.h) node_rename.h sim.h

all: $(addprefix test_min_,$(CONFIGS))

define node   # $(1) config, $(2) node prefix, $(3) number of MIN instances, $(4) SIM_NODE
out/$(1)/$(2)%.o: $(BMIN)/%.c $(HDRS) | out/$(1)
	$$(CC) $$(CFLAGS) -include $(BMIN)/config/$(1).h -DBENCH_CONFIG=\"$(1)\" -DNODE=$(2) -DBMIN_N_INST=$(3) -include node_rename.h -c -o $$@ $$<
out/$(1)/$(2)i2c_%.o: $(BMIN)/i2c/%.c $(HDRS) | out/$(1)
	$$(CC) $$(CFLAGS) -include $(BMIN)/config/$(1).h -DBENCH_CONFIG=\"$(1)\" -DNODE=$(2) -DBMIN_N_INST=$(3) -include node_rename.h -c -o $$@ $$<
out/$(1)/$(2)port_%.o: $(BMIN)/port/%.c $(HDRS) | out/$(1)
	$$(CC) $$(CFLAGS) -include $(BMIN)/config/$(1).h -DBENCH_CONFIG=\"$(1)\" -DNODE=$(2) -DBMIN_N_INST=$(3) -include node_rename.h -c -o $$@ $$<
out/$(1)/$(2)sim_bp.o: sim_bp.c $(HDRS) | out/$(1)
	$$(CC) $$(CFLAGS) -include $(BMIN)/config/$(1).h -DNODE=$(2) -DSIM_NODE=$(4) -include node_rename.h -c -o $$@ $$<
out/$(1)/$(2)min_p%.o: $(MINSRC)/min.c $(HDRS) | out/$(1)
	$$(CC) $$(MINFLAGS) -include $(BMIN)/config/$(1).h -DNODE=$(2) -DMIN_INST=p$$*_ -include node_rename.h \
	      -include $(BMIN)/min_inst_rename.h -c -o $$@ $$<
endef

NODE_OBJS = out/$(1)/$(2)transport.o out/$(1)/$(2)min_inst.o out/$(1)/$(2)i2c_min_chan.o \
            out/$(1)/$(2)port_min_port.o out/$(1)/$(2)sim_bp.o

define config
$(eval $(call node,$(1),m_,3,0))
$(eval $(call node,$(1),s0_,1,1))
$(eval $(call node,$(1),s1_,1,2))
$(eval $(call node,$(1),d_,1,9))
out/$(1):
	mkdir -p $$@
test_min_$(1): test_min.c ../bench/host_port.c $(call NODE_OBJS,$(1),m_) $(call NODE_OBJS,$(1),s0_) \
               $(call NODE_OBJS,$(1),s1_) out/$(1)/m_min_p0.o out/$(1)/m_min_p1.o out/$(1)/m_min_p2.o \
               out/$(1)/s0_min_p0.o out/$(1)/s1_min_p0.o out/$(1)/d_min_p0.o
	$$(CC) $$(CFLAGS) -include $(BMIN)/config/$(1).h -DBENCH_CONFIG=\"$(1)\" -o $$@ $$^
endef
$(foreach c,$(CONFIGS),$(eval $(call config,$(c))))

run: all
	@for c in $(CONFIGS); do ./test_min_$$c || exit 1; done

# Target-only code against the STM32/FreeRTOS headers of the master project
# (no ARM toolchain): bench/min, and the files of the two firmware projects
# that differ from PARSECS_RT_master/slave.
MP   := $(ROOT)/PARSECS_RT_master
SYSI := -isystem ../bench/syntax_stubs -isystem $(MP)/Drivers/STM32F4xx_HAL_Driver/Inc \
        -isystem $(MP)/Drivers/CMSIS/Device/ST/STM32F4xx/Include -isystem $(MP)/Drivers/CMSIS/Include \
        -isystem $(MP)/Middlewares/Third_Party/FreeRTOS/Source/include \
        -isystem $(MP)/Middlewares/Third_Party/FreeRTOS/Source/CMSIS_RTOS_V2 \
        -isystem $(MP)/Middlewares/Third_Party/FreeRTOS/Source/portable/GCC/ARM_CM4F \
        -isystem $(MP)/Middlewares/ST/STM32_USB_Device_Library/Core/Inc \
        -isystem $(MP)/Middlewares/ST/STM32_USB_Device_Library/Class/CDC/Inc
TFLAGS := -std=c11 -fsyntax-only -Wall -Wextra -Werror -Wno-int-to-pointer-cast -Wno-pointer-to-int-cast \
          -DBENCH -DUSE_HAL_DRIVER -DSTM32F407xx -DMIN_DEBUG_PRINTING -DBENCH_STACK=\"min\" \
          -I$(COMMON) -I$(BMIN) -I$(MINSRC) -I$(ROOT)/PARSECS
# CubeMX files are not -Wextra clean (unused "argument"): -Wall only there.
PFLAGS := $(subst -Wextra,-Wno-unused-parameter,$(TFLAGS))
syntax:
	@set -e; for c in $(CONFIGS); do \
	  for p in master slave; do \
	    P=$(ROOT)/BENCH_MIN_$$p; N=3; R=""; [ $$p = slave ] && { N=1; R="-DBENCH_SLAVE_INDEX=1"; }; \
	    INC="-I$$P/Core/Inc -I$$P/USB_DEVICE/App -I$$P/USB_DEVICE/Target -I$$P/Application $(SYSI)"; \
	    D="-DBENCH_CONFIG=\"$$c\" -DBMIN_N_INST=$$N $$R -include $(BMIN)/config/$$c.h"; \
	    for f in $(BMIN)/*.c $(BMIN)/i2c/*.c $(BMIN)/port/*.c; do \
	      $(CC) $(TFLAGS) $$D $$INC $$f; \
	    done; \
	    for f in $$P/Core/Src/freertos.c $$P/Core/Src/main.c $$P/Core/Src/i2c.c $$P/Core/Src/stm32f4xx_it.c $$P/USB_DEVICE/App/usbd_cdc_if.c; do \
	      $(CC) $(PFLAGS) $$D $$INC $$f; \
	    done; \
	    $(CC) -std=c11 -fsyntax-only -DUSE_HAL_DRIVER -DSTM32F407xx -DMIN_DEBUG_PRINTING -DMIN_INST=p0_ \
	      -include $(BMIN)/config/$$c.h -include $(BMIN)/min_inst_rename.h -I$(MINSRC) $(MINSRC)/min.c; \
	  done; \
	done; echo "syntax OK (bench/min, BENCH_MIN_master/slave, min.c; configs $(CONFIGS))"

clean:
	rm -rf out test_min_*

.PHONY: all run syntax clean
