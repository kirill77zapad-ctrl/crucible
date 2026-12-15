# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# Copyright (c) 2026 David Behnke
# This board's host tests, included by tests/host/Makefile and run from there. HERE is this directory, read while the
# file is included; recipes use $< (the test, first) and $^ instead, which keep the paths they were given
HERE := $(dir $(lastword $(MAKEFILE_LIST)))

# The factory calibration page (hardware-db25d.md 6)
TESTS   += db25dCalTest
db25dCalTest: $(HERE)db25dCalTest.c $(HERE)../calibration_db25d.c $(CORE)/radio/sql_rssi.c $(HERE)../db25d.h $(CORE)/radio/cal_curve.h \
		$(ROOT)/platform/hrc7000/dmr_rfburst_timing.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I$(ROOT)/platform/hrc7000 -I$(dir $<).. -Wshadow -o $@ $(filter %.c,$^)

# The first stage in front of the application (boot/db25d): the stub load, dropped frames, the window, a cold UART.
# The test includes boot.c, which includes the shared protocol (boot/hrc7000/stage.c)
TESTS   += bootDb25dTest
bootDb25dTest: $(HERE)bootDb25dTest.c $(ROOT)/boot/db25d/boot.c $(ROOT)/boot/hrc7000/stage.c
	$(CC) $(CFLAGS) -Wshadow -o $@ $<

# The speaker source and the line out gain in each state (audio_route_db25d.h)
TESTS   += audioRouteDb25dTest
audioRouteDb25dTest: $(HERE)audioRouteDb25dTest.c $(HERE)../audio_route_db25d.h
	$(CC) $(CFLAGS) -I$(dir $<).. -Wshadow -o $@ $<

# Transmit power tuning (pa_tune_db25d.c) over the page reader: no cap of its own, with one, and the switch off
DB25D_PAT = $(HERE)paTuneTest.c $(HERE)../pa_tune_db25d.c $(HERE)../calibration_db25d.c $(CORE)/radio/sql_rssi.c \
	$(HERE)../db25d.h $(CORE)/radio/cal_curve.h $(ROOT)/hal/hal_pa_tune.h
DB25D_PAT_FLAGS = -I$(ROOT)/hal -I$(ROOT)/platform/hrc7000 -I$(dir $<).. -Wshadow
TESTS   += db25dPaTuneTest db25dPaTuneTestCap db25dPaTuneTestOff
db25dPaTuneTest: $(DB25D_PAT)
	$(CC) $(CFLAGS) $(DB25D_PAT_FLAGS) -o $@ $(filter %.c,$^)
db25dPaTuneTestCap: $(DB25D_PAT)
	$(CC) $(CFLAGS) -DTEST_CAP=1 -DDB25D_PA_TUNE_MAX_VHF=2400u -DDB25D_PA_TUNE_MAX_UHF=1900u $(DB25D_PAT_FLAGS) -o $@ $(filter %.c,$^)
db25dPaTuneTestOff: $(DB25D_PAT)
	$(CC) $(CFLAGS) -DCONFIG_PA_TUNE=0 $(DB25D_PAT_FLAGS) -o $@ $(filter %.c,$^)

run-boards:: db25dCalTest bootDb25dTest audioRouteDb25dTest db25dPaTuneTest db25dPaTuneTestCap db25dPaTuneTestOff
	./db25dCalTest
	./bootDb25dTest
	./audioRouteDb25dTest
	./db25dPaTuneTest
	./db25dPaTuneTestCap
	./db25dPaTuneTestOff
