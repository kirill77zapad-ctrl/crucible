# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# Copyright (c) 2026 David Behnke
# The UV380 family's host tests, included by tests/host/Makefile and run from there. HERE is this directory, read while
# the file is included; recipes use $< (the test, first) and $^ instead, which keep the paths they were given
HERE := $(dir $(lastword $(MAKEFILE_LIST)))

# The calibration reader on a fake flash image, with the DM-1701's power conversion and with the MD-UV380's
TESTS   += calibrationTest calibrationTestMduv380
calibrationTest: $(HERE)calibrationTest.c $(HERE)../calibration_uvf.c $(HERE)../uvf.h $(CORE)/radio/cal_curve.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I$(ROOT)/platform/stm32f4 -Wshadow -I$(dir $<).. -o $@ $(filter %.c,$^)
calibrationTestMduv380: $(HERE)calibrationTest.c $(HERE)../calibration_uvf.c $(HERE)../uvf.h $(CORE)/radio/cal_curve.h
	$(CC) $(CFLAGS) -DTEST_MDUV380=1 -I$(ROOT)/hal -I$(ROOT)/platform/stm32f4 -Wshadow -I$(dir $<).. -o $@ $(filter %.c,$^)

# The power levels from the rows (power_uvf.h, radio/pa_level.h)
TESTS   += uvfPowerTest
uvfPowerTest: $(HERE)powerTest.c $(HERE)../power_uvf.h $(CORE)/radio/pa_level.h
	$(CC) $(CFLAGS) -I$(dir $<).. -Wshadow -o $@ $(filter %.c,$^)

# The backlight PWM steps (#330)
TESTS   += backlightTest
backlightTest: $(HERE)backlightTest.c $(HERE)../backlight_uvf.h $(ROOT)/tests/host/fuzz.h
	$(CC) $(CFLAGS) -I$(dir $<).. -I$(ROOT)/tests/host -Wshadow -o $@ $(filter %.c,$^)

# Transmit power tuning (pa_tune_uvf.c) on the calibration reader: a five-level radio, an eight-level one with its own
# cap, and the switch off
UVF_PAT_H := $(HERE)../uvf.h $(ROOT)/hal/hal_pa_tune.h $(CORE)/radio/cal_curve.h
TESTS   += uvfPaTuneTest uvfPaTuneTestCap uvfPaTuneTestOff
uvfPaTuneTest: $(HERE)paTuneTest.c $(HERE)../pa_tune_uvf.c $(HERE)../calibration_uvf.c $(UVF_PAT_H)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I$(ROOT)/platform/stm32f4 -Wshadow -I$(dir $<).. -o $@ $(filter %.c,$^)
uvfPaTuneTestCap: $(HERE)paTuneTest.c $(HERE)../pa_tune_uvf.c $(HERE)../calibration_uvf.c $(UVF_PAT_H)
	$(CC) $(CFLAGS) -DTEST_CAP=1 -I$(ROOT)/hal -I$(ROOT)/platform/stm32f4 -Wshadow -I$(dir $<).. -o $@ $(filter %.c,$^)
uvfPaTuneTestOff: $(HERE)paTuneTest.c $(HERE)../pa_tune_uvf.c $(HERE)../calibration_uvf.c $(UVF_PAT_H)
	$(CC) $(CFLAGS) -DCONFIG_PA_TUNE=0 -I$(ROOT)/hal -I$(ROOT)/platform/stm32f4 -Wshadow -I$(dir $<).. -o $@ $(filter %.c,$^)

run-boards:: calibrationTest calibrationTestMduv380 uvfPowerTest backlightTest uvfPaTuneTest uvfPaTuneTestCap uvfPaTuneTestOff
	./calibrationTest
	./calibrationTestMduv380
	./uvfPowerTest
	./backlightTest
	./uvfPaTuneTest
	./uvfPaTuneTestCap
	./uvfPaTuneTestOff
