# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# Copyright (c) 2026 David Behnke
# This board's host tests, included by tests/host/Makefile and run from there (paths are relative to tests/host)

MD9600   := $(ROOT)/boards/md9600
MD9600_T := $(MD9600)/tests

# The synthesizer and IF receiver drivers and the board's revision and frequency plan, with every revision built in,
# and again with only V4A / V5 as a single-revision image would have
MD9600_RF := $(MD9600_T)/md9600RfTest.c $(MD9600)/rev_md9600.c $(MD9600)/rfplan_md9600.c \
	$(ROOT)/drivers/rf/sky72310/sky72310.c $(ROOT)/drivers/rf/pll1590/pll1590.c $(ROOT)/drivers/rf/lmx2571/lmx2571.c \
	$(ROOT)/drivers/rf/ak2365a/ak2365a.c
MD9600_RF_H := $(MD9600)/rfplan_md9600.h $(ROOT)/drivers/rf/sky72310/sky72310.h $(ROOT)/drivers/rf/pll1590/pll1590.h \
	$(ROOT)/drivers/rf/lmx2571/lmx2571.h $(ROOT)/drivers/rf/ak2365a/ak2365a.h $(ROOT)/drivers/bus/wire3.h
MD9600_ALL := -DCONFIG_MD9600_V1V3=1 -DCONFIG_MD9600_V4=1 -DCONFIG_MD9600_V5=1
TESTS   += md9600RfTest md9600RfTestV5

md9600RfTest: $(MD9600_RF) $(MD9600_RF_H)
	$(CC) $(CFLAGS) -I$(MD9600) -Wshadow $(MD9600_ALL) -o $@ $(MD9600_RF)

md9600RfTestV5: $(MD9600_RF) $(MD9600_RF_H)
	$(CC) $(CFLAGS) -I$(MD9600) -Wshadow -DCONFIG_MD9600_V5=1 -o $@ $(MD9600_RF)

# The RF sequencing and the calibration rows against a fake board, with transmit in the build and without it
MD9600_SEQ := $(MD9600_T)/md9600RfSeqTest.c $(MD9600)/rfseq_md9600.c $(MD9600)/cal_md9600.c $(MD9600)/rfcal_md9600.c \
	$(MD9600)/pa_tune_md9600.c \
	$(MD9600)/hwopt_md9600.c $(ROOT)/drivers/cal/calblock/calblock.c $(filter-out $(MD9600_T)/md9600RfTest.c,$(MD9600_RF)) \
	$(CORE)/radio/ref_trim.c
MD9600_SEQ_H := $(MD9600_RF_H) $(MD9600)/rfseq_md9600.h $(MD9600)/md9600.h $(CORE)/radio/ref_trim.h
TESTS   += md9600RfSeqTest md9600RfSeqTestNoTx md9600RfSeqTestV5

md9600RfSeqTest: $(MD9600_SEQ) $(MD9600_SEQ_H)
	$(CC) $(CFLAGS) -I$(MD9600) -I$(ROOT)/hal -Wshadow $(MD9600_ALL) -DCONFIG_MD9600_TX=1 -o $@ $(MD9600_SEQ)

md9600RfSeqTestNoTx: $(MD9600_SEQ) $(MD9600_SEQ_H)
	$(CC) $(CFLAGS) -I$(MD9600) -I$(ROOT)/hal -Wshadow $(MD9600_ALL) -DCONFIG_MD9600_TX=0 -o $@ $(MD9600_SEQ)

md9600RfSeqTestV5: $(MD9600_SEQ) $(MD9600_SEQ_H)
	$(CC) $(CFLAGS) -I$(MD9600) -I$(ROOT)/hal -Wshadow -DCONFIG_MD9600_V5=1 -DCONFIG_MD9600_TX=1 -o $@ $(MD9600_SEQ)

# The calibration and option block reader on the generic calibration block (synthetic blocks only)
MD9600_CAL := $(MD9600_T)/md9600CalTest.c $(MD9600)/cal_md9600.c $(ROOT)/drivers/cal/calblock/calblock.c
TESTS   += md9600CalTest

md9600CalTest: $(MD9600_CAL) $(MD9600)/cal_md9600.h $(ROOT)/drivers/cal/calblock/calblock.h $(CORE)/radio/cal_curve.h
	$(CC) $(CFLAGS) -I$(MD9600) -I$(ROOT)/hal -Wshadow -o $@ $(MD9600_CAL)

# The speaker routing's pin levels (speaker_md9600.h)
TESTS   += md9600AudioTest

md9600AudioTest: $(MD9600_T)/md9600AudioTest.c $(MD9600)/speaker_md9600.h
	$(CC) $(CFLAGS) -I$(MD9600) -Wshadow -o $@ $(MD9600_T)/md9600AudioTest.c

# The data flash map under core/storage and core/settings and the board record sector, on spiNorTest.c's chip model
MD9600_STORE := $(MD9600)/store_md9600.c $(MD9600)/rev_md9600.c $(CORE)/storage/record_sector.c
TESTS   += md9600StoreTest

md9600StoreTest: $(MD9600_T)/md9600StoreTest.c spiNorTest.c $(ROOT)/drivers/flash/spi_nor/spi_nor.c \
                 $(ROOT)/drivers/flash/spi_nor/spi_nor.h $(STORE) $(wildcard $(CORE)/storage/*.h $(CORE)/settings/*.h) \
                 $(MD9600_STORE) $(MD9600)/store_md9600.h $(MD9600)/rfplan_md9600.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -I$(MD9600) -Wshadow $(MD9600_ALL) -o $@ $(MD9600_T)/md9600StoreTest.c \
		$(ROOT)/drivers/flash/spi_nor/spi_nor.c $(CORE)/storage/storage.c $(CORE)/settings/settings.c $(MD9600_STORE)

# The FM sub-audio from the HR_C6000 (subtone_chip_md9600.c) and its driver calls, against a fake chip
MD9600_TONE := $(MD9600_T)/md9600SubtoneTest.c $(MD9600)/subtone_chip_md9600.c $(ROOT)/drivers/modem/hrc6000/hrc6000.c \
	$(ROOT)/drivers/modem/hrc_common/hrc.c $(ROOT)/drivers/modem/hrc_common/hrc6000_dmr.c $(CORE)/dmr/fec/dmrFec.c \
	$(CORE)/dmr/fec/dmrSoftComb.c $(CORE)/dmr/ambe/ambeFec.c
TESTS   += md9600SubtoneTest

md9600SubtoneTest: $(MD9600_TONE) $(MD9600)/subtone_chip_md9600.h $(ROOT)/drivers/modem/hrc6000/hrc6000.h
	$(CC) $(CFLAGS) -I$(MD9600) -I$(ROOT)/hal -Wshadow -o $@ $(MD9600_TONE)

# Build the board's gain hook and the modem driver against a fake register bus.
MD9600_MIC := $(MD9600_T)/md9600MicGainTest.c $(ROOT)/drivers/modem/hrc6000/hrc6000.c $(ROOT)/drivers/modem/hrc_common/hrc.c
TESTS   += md9600MicGainTest

out/gen/md9600_mic_gain_hook.h: $(MD9600_T)/mic_gain_hook.awk $(MD9600)/c6000_md9600.c
	@mkdir -p $(@D)
	awk -f $^ > $@.tmp && mv $@.tmp $@

md9600MicGainTest: $(MD9600_MIC) $(MD9600)/md9600.h $(ROOT)/drivers/modem/hrc6000/hrc6000.h out/gen/md9600_mic_gain_hook.h
	$(CC) $(CFLAGS) -I$(MD9600) -I$(ROOT)/hal -Wshadow -DCONFIG_MD9600_DMR_TX=1 -o $@ $(MD9600_MIC)

run-boards:: md9600RfTest md9600RfTestV5 md9600RfSeqTest md9600RfSeqTestNoTx md9600RfSeqTestV5 md9600CalTest \
             md9600AudioTest md9600StoreTest md9600SubtoneTest md9600MicGainTest md9600PaTuneTest md9600PaTuneTestOff
	./md9600RfTest
	./md9600RfTestV5
	./md9600CalTest
	./md9600RfSeqTest
	./md9600RfSeqTestNoTx
	./md9600RfSeqTestV5
	./md9600AudioTest
	./md9600StoreTest
	./md9600SubtoneTest
	./md9600MicGainTest
	./md9600PaTuneTest
	./md9600PaTuneTestOff

# Transmit power tuning (pa_tune_md9600.c) on the calibration reader and the PA levels, with the switch on and off
MD9600_PAT := $(MD9600_T)/md9600PaTuneTest.c $(MD9600)/pa_tune_md9600.c $(MD9600)/rfcal_md9600.c $(MD9600)/cal_md9600.c \
	$(ROOT)/drivers/cal/calblock/calblock.c
MD9600_PAT_H := $(MD9600)/md9600.h $(MD9600)/cal_md9600.h $(MD9600)/store_md9600.h $(ROOT)/hal/hal_pa_tune.h
TESTS   += md9600PaTuneTest md9600PaTuneTestOff

md9600PaTuneTest: $(MD9600_PAT) $(MD9600_PAT_H)
	$(CC) $(CFLAGS) -I$(MD9600) -I$(ROOT)/hal -Wshadow $(MD9600_ALL) -DCONFIG_MD9600_TX=1 -o $@ $(MD9600_PAT)

md9600PaTuneTestOff: $(MD9600_PAT) $(MD9600_PAT_H)
	$(CC) $(CFLAGS) -I$(MD9600) -I$(ROOT)/hal -Wshadow $(MD9600_ALL) -DCONFIG_MD9600_TX=1 -DCONFIG_PA_TUNE=0 -o $@ $(MD9600_PAT)
