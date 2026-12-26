# MRV308_Rebuild GD32F330G8 application (built and host-tested; hardware install pending).
# Needs arm-none-eabi-gcc (newlib-nano for memcpy/strcmp) and Python 3 for packaging.
#   make                          -> build/app.elf, build/app.bin, size report
#   make test                     -> host unit tests (HOSTCC, default gcc)
#   make package DUMP=<path to GD32F330G8U6_internal_flash_08000000_64KiB.bin>
#                                 -> build/mrv308_rebuild_mcu.{bin,hex} for 0x08000C00
CC      = arm-none-eabi-gcc
OBJCOPY = arm-none-eabi-objcopy
SIZE    = arm-none-eabi-size
VERSION ?= 0.1-dev
BUILD   ?= $(shell python3 -c "import time;print(int(time.time()))")

CFLAGS  = -mcpu=cortex-m4 -mthumb -mfloat-abi=soft -Os -std=gnu99 -Wall -Wextra \
          -ffunction-sections -fdata-sections -fno-common \
          -DFW_VERSION=\"$(VERSION)\" -DFW_VERSION_STR=\"$(VERSION)\" -DFW_BUILD=$(BUILD)u
LDFLAGS = -nostartfiles -specs=nano.specs -Wl,--gc-sections -Wl,-Map=build/app.map -T gd32f330g8_app.ld

SRC = startup.c main.c hal.c fpga_link.c fpga_load.c mdio.c spiflash.c store.c netif.c \
      http.c jobs.c jrec.c telemetry.c jsonw.c iperf3_ctrl.c sntp.c journal.c calib.c pico.c

all: build/app.bin
build:
	mkdir -p build
build/app.elf: $(SRC) *.h gd32f330g8_app.ld | build
	$(CC) $(CFLAGS) $(SRC) $(LDFLAGS) -o $@
	$(SIZE) $@
build/app.bin: build/app.elf
	$(OBJCOPY) -O binary $< $@
package: build/app.bin
	python3 ../host/make_package.py --app build/app.bin --dump "$(DUMP)" \
	    --version "MRV308_Rebuild_MCU_$(VERSION)" --out build/mrv308_rebuild_mcu
HOSTCC ?= gcc
test: | build                          # host unit tests: fw/test/test_sntp.c (T-6), test_journal.c, test_store.c, test_recovery.c, test_calib.c, test_http.c, test_telemetry.c, test_iperf3.c, test_jobs.c, test_main.c
	$(HOSTCC) -std=c99 -Wall -Wextra -O1 -I. -o build/test_sntp test/test_sntp.c sntp.c
	$(HOSTCC) -std=c99 -Wall -Wextra -O1 -I. -o build/test_journal test/test_journal.c journal.c
	$(HOSTCC) -std=c99 -Wall -Wextra -O1 -I. -o build/test_store test/test_store.c store.c journal.c
	$(HOSTCC) -std=c99 -Wall -Wextra -O1 -I. -o build/test_recovery test/test_recovery.c jrec.c journal.c
	$(HOSTCC) -std=c99 -Wall -Wextra -O1 -I. -o build/test_calib test/test_calib.c calib.c -lm
	$(HOSTCC) -std=c99 -Wall -Wextra -O1 -I. -o build/test_http test/test_http.c http.c jsonw.c
	$(HOSTCC) -std=c99 -Wall -Wextra -O1 -I. -o build/test_telemetry test/test_telemetry.c telemetry.c calib.c sntp.c jsonw.c pico.c -lm
	$(HOSTCC) -std=c99 -Wall -Wextra -O1 -I. -o build/test_iperf3 test/test_iperf3.c iperf3_ctrl.c
	$(HOSTCC) -std=c99 -Wall -Wextra -O1 -I. -o build/test_jobs test/test_jobs.c jobs.c iperf3_ctrl.c journal.c jrec.c jsonw.c
	$(HOSTCC) -std=c99 -Wall -Wextra -O1 -I. -o build/test_main test/test_main.c pico.c
	./build/test_sntp && ./build/test_journal && ./build/test_store && ./build/test_recovery && ./build/test_calib && ./build/test_http && ./build/test_telemetry && ./build/test_iperf3 && ./build/test_jobs && ./build/test_main
clean:
	rm -rf build
.PHONY: all package test clean
