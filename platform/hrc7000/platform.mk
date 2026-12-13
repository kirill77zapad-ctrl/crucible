# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# HR_C7000 (C-SKY CK803S): csky-elf GCC 14 with newlib built for ck803s (tools/build-csky-toolchain.sh), FreeRTOS on
# our port of the CDK CK802 port (platform/hrc7000/freertos)
# ~/toolchains/csky-elf (the build script's default), else csky-elf-gcc on PATH (the CI image), else /usr/bin
CSKY_GCC_DIR ?= $(firstword $(wildcard $(HOME)/toolchains/csky-elf/bin/) \
	$(dir $(shell command -v csky-elf-gcc 2>/dev/null)) /usr/bin/)
CROSS ?= $(CSKY_GCC_DIR)csky-elf-
CC := $(CROSS)gcc
OBJCOPY := $(CROSS)objcopy
SIZE := $(CROSS)size

# Little endian, no FPU, no DSP, no high registers (r16-r31): the context switch saves r0-r13 and r15 only
CPUFLAGS := -mcpu=ck803s -mlittle-endian -mno-high-registers -msoft-float
# Bytes a task's stack holds beyond its call chain (make stack-check): an interrupt or a yield saves 17 words there
# (freertos/portasm.S), then a handler runs on the interrupt stack with interrupts off, so frames never nest
STACK_OVERHEAD := 68
# The handlers run one at a time on the interrupt stack (its ends in the linker script, so its size is the one linked):
# every function passed to hrc_irq_register must fit it with the margin (crash-log.md: the interrupt stack's canary
# catches what slips past)
STACK_IRQ := --irq-stack-symbols __irq_stack_bottom,__irq_stack_top --irq-register hrc_irq_register
# main() runs on the top of the RTOS heap until the scheduler starts (common.ld): checked against that size too, since
# below it lie the first tasks' stacks rather than free RAM
STACK_IRQ += --startup-stack-symbols __startup_stack_bottom,__stack_top

RTOS := third_party/FreeRTOS-Kernel

# The sources common.ld places in SRAM (.ramfunc) by object file name: the modem slot engine, the split duplex BS
# outbound and the DMR glue, which every modem interrupt runs. Under LTO an object's code moves to the link's
# partitions and loses its name, so these are compiled without it. A by-name rule added to common.ld goes here too:
# the placement check after each link (tools/check_ram_placement.py) fails otherwise
HRC_RAM_BY_FILE := drivers/modem/hrc7000/hrc7000_dmr.c drivers/modem/hrc7000/hrc7000_bs.c platform/hrc7000/dmr_glue.c
LTO_EXCLUDE += $(HRC_RAM_BY_FILE)
# LTO inlines across files, so some tasks' deepest chains grow (make stack-check, bytes, the deepest board): radio
# +452, host +224..280, start +208 (on one board 56 over), m17b +176. Each gets that back in words, start 16 more
# (its deepest board kept 24 bytes over the 128-byte margin, which an unrelated change could take): 1,192 bytes of
# RTOS heap in all, which the boards' heaps add (freertos_board.h) from the SRAM LTO frees (about 2 KB)
# Without DMR (an FM-only build) the radio task's chain is 2,192 bytes on the deepest board: 640 words
MCU_DEFS += -DRADIO_TASK_STACK_DMR=892 -DHOSTLINK_TASK_STACK_DEBUGLINK=822 -DSTART_TASK_STACK=724 -DM17_BENCH_STACK=556u \
	-DRADIO_TASK_STACK_FM=640
# The link's own script (its INCLUDEs followed in -L), and the functions HRC_RAMFUNC / AIR_ISR place in .ramfunc read
# from the ELF's symbols
PLACEMENT_CHECK = python3 tools/check_ram_placement.py --map $(TARGET).map --lto $(LTO) \
	--lto-exclude '$(LTO_EXCLUDE)' --elf $@ --objdump $(CROSS)objdump --build $(BUILD) \
	-L platform/$(PLATFORM) $(LDSCRIPT)

$(if $(APP_BASE),,$(error boards/$(BOARD)/board.mk: APP_BASE, the image address, is missing))
# The low SRAM below the codec window (common.ld .ram_lo, zeroed by crt0) holds the state the core marks RFOUNDRY_CPU_RAM. A
# board whose linker script has no such section sets CPU_RAM_SECTION empty
CPU_RAM_SECTION ?= .ram_lo
MCU_DEFS += $(if $(CPU_RAM_SECTION),-DRFOUNDRY_CPU_RAM_SECTION='"$(CPU_RAM_SECTION)"')
# The cold state the core marks RFOUNDRY_COLD_RAM (common.ld .modem_bss, zeroed by crt0): in the board's part of the
# modem SRAM when its memory.ld gives one, else in RAM after bss
MCU_DEFS += -DRFOUNDRY_COLD_RAM_SECTION='".modem_bss"'
# Hot code the core marks RFOUNDRY_HOT_CODE (common.ld .ramfunc, copied by crt0): the XIP flash's cache misses cost
# the soft modem's per-sample and per-symbol work more than its instructions do
MCU_DEFS += -DRFOUNDRY_HOT_CODE_SECTION='".ramfunc"'
# The host port is a UART (hrc_host_uart_stream): the host link checks a lone 0xE0 or 0xC0 for line noise
MCU_DEFS += -DHAL_HOST_PORT_UART=1
LDSCRIPT ?= boards/$(BOARD)/memory.ld
# The DMR vocoder lends its one codec state block (vocoder.c) to P25 voice while no DMR voice runs (hal_vocoder.h lend)
MCU_DEFS += $(if $(filter y,$(CONFIG_DMR)),-DHAL_VOCODER_LEND_BYTES=0x1C00)
MCU_DEFS += $(if $(filter y,$(CONFIG_DMR)),-DHAL_VOCODER_DECODE_BYTES=0x1400)

# drivers/gps/*: the shared GPS receive ring under gps_hrc.c (unreferenced, so linked out, on a radio without a GPS)
PLATFORM_DIRS := platform/hrc7000 platform/hrc7000/freertos drivers/gps/nmea_line drivers/gps/gps_rx
PLATFORM_INC := -I$(RTOS)/include -Iplatform/hrc7000/freertos

PLATFORM_3P_SRC := $(RTOS)/tasks.c $(RTOS)/queue.c $(RTOS)/list.c $(RTOS)/timers.c $(RTOS)/event_groups.c \
	$(RTOS)/portable/MemMang/heap_4.c

# Our own start-up (crt0.S) and syscalls; newlib for memcpy / snprintf and friends
LDSPECS := -nostartfiles --specs=nosys.specs -Wl,--no-warn-rwx-segments
BIN_SECTIONS := .text .rodata .ramfunc .data
