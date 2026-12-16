# SPDX-License-Identifier: MIT AND GPL-3.0-or-later
# Copyright (c) 2026 The RadioFoundry Authors
# Copyright (c) 2026 David Behnke
# Copyright (c) 2026 Open25-DM32 Authors
# Copyright (c) 2026 Henri Lavikainen OH6HL (changes)
## Host unit tests for the hardware independent parts of the firmware
##
##   make -C tests/host
##   make -C tests/host COVERAGE=1     instrumented for line coverage (tools/coverage.sh makes the report)
##   make -C tests/host SANITIZE=1     under AddressSanitizer and UndefinedBehaviorSanitizer (any report fails the test)

ROOT    := ../..
CORE    := $(ROOT)/core
CC      ?= cc
PYTHON  ?= python3
# COVERAGE=1: gcov instrumentation (GCC and clang both take --coverage); each test writes its .gcda files here
COVFLAGS := $(if $(filter 1,$(COVERAGE)),--coverage -O0)
# SANITIZE=1: ASan + UBSan (Apple clang and GCC); UBSan stops at the first report instead of printing and going on.
# Build from clean when switching (make clean): the binaries don't depend on the flags. Not optimized, like the plain
# build: with __OPTIMIZE__ glibc's headers use extern inline and fortified functions, which don't build with
# __attribute__ defined away below.
SANITIZERS := address,undefined
SANFLAGS := $(if $(filter 1,$(SANITIZE)),-fsanitize=$(SANITIZERS) -fno-sanitize-recover=undefined -fno-omit-frame-pointer)
export ASAN_OPTIONS ?= abort_on_error=0:detect_stack_use_after_return=1:strict_string_checks=1
export UBSAN_OPTIONS ?= print_stacktrace=1:halt_on_error=1
CFLAGS  := -std=gnu99 -Wall -Wextra -Wno-unused-parameter -g $(COVFLAGS) $(SANFLAGS) -I$(CORE) -I$(ROOT)/drivers -Iout/gen '-D__attribute__(x)='  # the firmware's linker section attributes are ARM ELF only;
# out/gen: the language tables and the text keys i18n.h includes (below)

DATA    := $(CORE)/dmr/dmrData.c
FRAME   := $(CORE)/hotspot/dmrDataFrame.c $(CORE)/dmr/fec/dmrFec.c $(CORE)/dmr/fec/dmrSoftComb.c
# Accept invalid CRC's repeat check (core/fec/rx_seen.c): every test of the DMR call, Tier III or P25 trunking
RXSEEN  := $(CORE)/fec/rx_seen.c

# Run a test that prints a line per check, showing only its summary line (the last 20 lines when it fails). Not a pipe
# into tail: without pipefail, which make 3.81 can't set, a pipe's status is tail's and a failing test would pass.
summary = @echo ./$(1); ./$(1) > $(1).out; status=$$?; if [ $$status = 0 ]; then tail -1 $(1).out; else tail -20 $(1).out; fi; exit $$status

TSHARK  ?= $(firstword $(wildcard /Applications/Wireshark*.app/Contents/MacOS/tshark) $(shell command -v tshark))

TESTS   := digitalAgcTest dmrFecTest dmrSoftBptcTest dmrSoftCombTest sfrTest dmrDataTest dmrDataServiceTest hotspotDataTest hotspotUplinkTest dmrPrivacyTest \
           ipGatewayTest ipGatewayTest16 ipGatewayTestShared ipGatewayTestAir440 spkAuxTest spkAuxTestMux

all: run

# A board can size each CDC FIFO independently in serial and network builds.
run: run-usb-cdc-config
run-usb-cdc-config:
	@set -e; for network in 0 1; do \
		flags="-fsyntax-only -Werror -DCFG_TUSB_MCU=1 -DCONFIG_USB_NETWORK=$$network"; \
		$(CC) $(CFLAGS) $$flags -DEXPECTED_RX=512 -DEXPECTED_TX=512 usbCdcConfigTest.c; \
		$(CC) $(CFLAGS) $$flags -DEXPECTED_RX=256 -DEXPECTED_TX=512 -DCFG_TUD_CDC_RX_BUFSIZE=256 usbCdcConfigTest.c; \
		$(CC) $(CFLAGS) $$flags -DEXPECTED_RX=512 -DEXPECTED_TX=1024 -DCFG_TUD_CDC_TX_BUFSIZE=1024 usbCdcConfigTest.c; \
		$(CC) $(CFLAGS) $$flags -DEXPECTED_RX=256 -DEXPECTED_TX=1024 \
			-DCFG_TUD_CDC_RX_BUFSIZE=256 -DCFG_TUD_CDC_TX_BUFSIZE=1024 usbCdcConfigTest.c; \
		$(CC) $(CFLAGS) $$flags -DEXPECTED_RX=64 -DEXPECTED_TX=1 \
			-DCFG_TUD_CDC_RX_BUFSIZE=64 -DCFG_TUD_CDC_TX_BUFSIZE=1 usbCdcConfigTest.c; \
		$(CC) $(CFLAGS) $$flags -DEXPECTED_RX=32768 -DEXPECTED_TX=32768 \
			-DCFG_TUD_CDC_RX_BUFSIZE=32768 -DCFG_TUD_CDC_TX_BUFSIZE=32768 usbCdcConfigTest.c; \
		for sizes in 63/512 512/0 32769/512 512/32769; do \
			rx=$${sizes%/*}; tx=$${sizes#*/}; \
			if $(CC) $(CFLAGS) $$flags -DEXPECTED_RX=$$rx -DEXPECTED_TX=$$tx \
				-DCFG_TUD_CDC_RX_BUFSIZE=$$rx -DCFG_TUD_CDC_TX_BUFSIZE=$$tx usbCdcConfigTest.c 2>/dev/null; then \
				printf 'usbCdcConfigTest: accepted invalid RX/TX sizes %s\n' "$$sizes" >&2; exit 1; \
			fi; \
		done; \
	done
	@printf '%s\n' 'usbCdcConfigTest: passed 12 valid and 8 invalid configurations'
.PHONY: run-usb-cdc-config

dmrFecTest: dmrFecTest.c $(CORE)/dmr/fec/dmrFec.c $(CORE)/dmr/fec/dmrFec.h
	$(CC) $(CFLAGS) -o $@ dmrFecTest.c $(CORE)/dmr/fec/dmrFec.c

dmrSoftBptcTest: dmrSoftBptcTest.c $(CORE)/dmr/fec/dmrSoftBptc.c $(CORE)/dmr/fec/dmrSoftBptc.h $(CORE)/dmr/fec/dmrFec.c
	$(CC) $(CFLAGS) -o $@ dmrSoftBptcTest.c $(CORE)/dmr/fec/dmrSoftBptc.c $(CORE)/dmr/fec/dmrFec.c -lm

dmrSoftCombTest: dmrSoftCombTest.c $(CORE)/dmr/fec/dmrSoftComb.c $(CORE)/dmr/fec/dmrSoftComb.h $(CORE)/dmr/fec/dmrFec.c
	$(CC) $(CFLAGS) -o $@ dmrSoftCombTest.c $(CORE)/dmr/fec/dmrSoftComb.c $(CORE)/dmr/fec/dmrFec.c -lm

SOURCES := dmrDataTest.c $(DATA) $(FRAME)

dmrDataTest: $(SOURCES) $(CORE)/dmr/dmrData.h $(CORE)/hotspot/dmrDataFrame.h
	$(CC) $(CFLAGS) -o $@ $(SOURCES)

HSDATA  := hotspotDataTest.c $(CORE)/hotspot/hotspotData.c $(DATA) $(FRAME)

hotspotDataTest: $(HSDATA) $(CORE)/hotspot/hotspotData.h
	$(CC) $(CFLAGS) -o $@ $(HSDATA)

# The simplex hotspot's RF -> host call tracking, against a checker of the uplink stream
hotspotUplinkTest: hotspotUplinkTest.c $(CORE)/hotspot/hotspotUplink.c $(CORE)/hotspot/hotspotUplink.h
	$(CC) $(CFLAGS) -o $@ hotspotUplinkTest.c $(CORE)/hotspot/hotspotUplink.c

IPGW    := ipGatewayTest.c $(CORE)/dmr/ipGateway.c $(DATA)

# The speaker's second output (core/radio/spk_aux.c)
spkAuxTest: spkAuxTest.c $(CORE)/radio/spk_aux.c $(CORE)/radio/spk_aux.h $(ROOT)/hal/hal_audio.h
	$(CC) $(CFLAGS) $(CORE_HAL) -DCONFIG_NET_USRP=0 -DCONFIG_APRS_RX=0 -o $@ spkAuxTest.c \
	      $(CORE)/radio/spk_aux.c
# ... with the audio mux, whose wrapper runs the step instead of spk_aux's own
spkAuxTestMux: spkAuxTest.c $(CORE)/radio/spk_aux.c $(CORE)/radio/spk_aux.h $(CORE)/usbaudio/audio_mux.c $(ROOT)/hal/hal_audio.h
	$(CC) $(CFLAGS) $(CORE_HAL) -DCONFIG_NET_USRP=1 -DSPK_AUX_MUX -o $@ spkAuxTest.c \
	      $(CORE)/radio/spk_aux.c $(CORE)/usbaudio/audio_mux.c $(CORE)/usbaudio/pcm_slip.c

ipGatewayTest: $(IPGW) $(CORE)/dmr/ipGateway.h
	$(CC) $(CFLAGS) -o $@ $(IPGW)

# The same gateway test with a /16 plan on a shared /15 link: radios 10.250.0.0/16, their hosts (the peripheral range)
# 10.251.0.0/16, talkgroups 10.252.0.0/16, multicast 239.250.0.0/16
IPGW16  := -DIPGW_INDIVIDUAL_NET=0x0AFA0000u -DIPGW_INDIVIDUAL_PREFIX=16 -DIPGW_GROUP_NET=0x0AFC0000u -DIPGW_GROUP_PREFIX=16 \
           -DIPGW_MULTICAST_NET=0xEFFA0000u -DIPGW_MULTICAST_PREFIX=16 -DIPGW_LINK_PREFIX=15 '-DPCAP_NAME="ipGatewayTest16.pcap"'

ipGatewayTest16: $(IPGW) $(CORE)/dmr/ipGateway.h
	$(CC) $(CFLAGS) $(IPGW16) -o $@ $(IPGW)

# The default ranges on a shared /7 link (12.0.0.0/7: the radios and their hosts) instead of the /32
ipGatewayTestShared: $(IPGW) $(CORE)/dmr/ipGateway.h
	$(CC) $(CFLAGS) -DIPGW_LINK_PREFIX=7 '-DPCAP_NAME="ipGatewayTestShared.pcap"' -o $@ $(IPGW)

# An air narrower than the link, which no radio has: runs the ICMP fragmentation needed path (usb-network.md 3.2)
ipGatewayTestAir440: $(IPGW) $(CORE)/dmr/ipGateway.h
	$(CC) $(CFLAGS) -DIPGW_AIR_MTU=440 '-DPCAP_NAME="ipGatewayTestAir440.pcap"' -o $@ $(IPGW)

# The data service (replies, signaling, our SMS, ARS, LRRP, the API mailbox) on a fake host
SVC     := dmrDataServiceTest.c $(DATA) $(FRAME) $(CORE)/dmr/dmrLrrp.c $(CORE)/dmr/dmr_emergency.c $(CORE)/dmr/call/dmr_lc.c \
           $(CORE)/position/nmea.c

dmrDataServiceTest: $(SVC) $(CORE)/dmr/dmrDataService.c $(CORE)/dmr/dmrDataService.h $(CORE)/dmr/dmr_data_api.h
	$(CC) $(CFLAGS) -o $@ $(SVC) -lm

# The same without Motorola TMS format support (CONFIG_DMR_TMS=0, docs/spec/dmr-data.md 5.1)
TESTS   += dmrDataServiceTestNoTms
dmrDataServiceTestNoTms: $(SVC) $(CORE)/dmr/dmrDataService.c $(CORE)/dmr/dmrDataService.h $(CORE)/dmr/dmr_data_api.h
	$(CC) $(CFLAGS) -DCONFIG_DMR_TMS=0 -o $@ $(SVC) -lm

# LRRP on its own: request decoding (malformed and mutated too), the answers' bounds, the distance
TESTS   += lrrpTest
lrrpTest: lrrpTest.c fuzz.h $(CORE)/dmr/dmrLrrp.c $(CORE)/dmr/dmrLrrp.h $(CORE)/dmr/call/dmr_lc.c $(CORE)/dmr/fec/dmrFec.c $(CORE)/dmr/fec/dmrSoftComb.c
	$(CC) $(CFLAGS) -Wshadow -o $@ lrrpTest.c $(CORE)/dmr/dmrLrrp.c $(CORE)/dmr/call/dmr_lc.c $(CORE)/dmr/fec/dmrFec.c $(CORE)/dmr/fec/dmrSoftComb.c -lm

# The air queue on a fake data service (docs/spec/dmr-data.md 12): byte ring, order, wrap, refusals, timing
# The shared FEC of the modes on the air interface (core/fec) against the standard's matrices, and the framer
# (core/air) on made-up symbol streams
FEC     := $(filter-out $(RXSEEN),$(wildcard $(CORE)/fec/*.c))
TESTS   += fecTest airFramerTest
fecTest: fecTest.c $(FEC) $(wildcard $(CORE)/fec/*.h)
	$(CC) $(CFLAGS) -Wshadow -o $@ fecTest.c $(FEC)

# P25 data units, their FEC and a call through the framer (core/p25)
P25     := $(CORE)/p25/p25_unit.c $(CORE)/p25/p25_rx.c $(CORE)/p25/p25_call.c
TESTS   += p25Test
p25Test: p25Test.c $(P25) $(CORE)/p25/p25.h $(CORE)/air/air_framer.c $(CORE)/air/air_framer.h $(FEC)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ p25Test.c $(P25) $(CORE)/air/air_framer.c $(FEC)

# The HR_C6000 as an air interface provider (its physical layer mode) on a simulated chip
HRCAIR  := $(ROOT)/drivers/modem/hrc_common/hrc6000_air.c $(ROOT)/drivers/modem/hrc_common/hrc6000_dmr.c $(CORE)/dmr/ambe/ambeFec.c \
           $(ROOT)/drivers/modem/hrc6000/hrc6000.c $(ROOT)/drivers/modem/hrc_common/hrc.c $(CORE)/dmr/fec/dmrFec.c $(CORE)/dmr/fec/dmrSoftComb.c
# The FM copy contention fixture also runs the radio's AMBE queue and portable watchdog.
HRCAIR_PTT := $(CORE)/dmr/ambe/ambeVoice.c $(CORE)/audio/rx_agc.c $(CORE)/radio/sigtone.c $(CORE)/radio/beep.c $(CORE)/app/watchdog.c
TESTS   += hrc6000AirTest
hrc6000AirTest: hrc6000AirTest.c fuzz.h $(HRCAIR) $(HRCAIR_PTT) $(ROOT)/drivers/modem/hrc_common/hrc6000_air.h $(ROOT)/hal/hal_air.h \
                  $(CORE)/dmr/ambe/ambeVoice.h $(CORE)/app/watchdog.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_P25=1 -DCONFIG_WATCHDOG=1 -DCONFIG_CRASH_LOG=1 \
		-o $@ hrc6000AirTest.c $(HRCAIR) $(HRCAIR_PTT)

# The P25 engine and the air interface session under it: two radios on made-up providers
TESTS   += p25EngineTest
p25EngineTest: p25EngineTest.c $(CORE)/p25/p25_engine.c $(CORE)/p25/p25_engine.h $(CORE)/air/air_session.c $(CORE)/air/air_session.h $(CORE)/air/air_framer.c $(P25) $(FEC)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ p25EngineTest.c $(CORE)/p25/p25_engine.c $(CORE)/air/air_session.c $(CORE)/air/air_framer.c $(P25) $(FEC)

# NXDN frames, their FEC and calls through the framer (core/nxdn); the engine on two made-up providers
NXDN    := $(CORE)/nxdn/nxdn_frame.c $(CORE)/nxdn/nxdn_rx.c $(CORE)/nxdn/nxdn_call.c
TESTS   += nxdnTest nxdnEngineTest
TESTS   += nxdnScrambleTest
nxdnScrambleTest: nxdnScrambleTest.c $(CORE)/nxdn/nxdn_scramble.c $(CORE)/nxdn/nxdn_scramble.h $(CORE)/dmr/ambe/ambeFec.c
	$(CC) $(CFLAGS) -Wshadow -o $@ nxdnScrambleTest.c $(CORE)/nxdn/nxdn_scramble.c $(CORE)/dmr/ambe/ambeFec.c
run: run-nxdn-scramble
run-nxdn-scramble: nxdnScrambleTest
	./nxdnScrambleTest
.PHONY: run-nxdn-scramble
nxdnTest: nxdnTest.c $(NXDN) $(wildcard $(CORE)/nxdn/*.h) $(CORE)/air/air_framer.c $(FEC) $(CORE)/dmr/ambe/ambeFec.c
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ nxdnTest.c $(NXDN) $(CORE)/air/air_framer.c $(FEC) $(CORE)/dmr/ambe/ambeFec.c
nxdnEngineTest: nxdnEngineTest.c $(CORE)/nxdn/nxdn_engine.c $(CORE)/air/air_voice.c $(NXDN) $(CORE)/nxdn/nxdn_scramble.c $(CORE)/dmr/ambe/ambeFec.c $(wildcard $(CORE)/nxdn/*.h) $(CORE)/air/air_session.c $(CORE)/air/air_framer.c $(CORE)/air/air_softmodem.c $(FEC)
	$(CC) $(CFLAGS) -DCONFIG_NXDN_SCRAMBLER=1 -I$(ROOT)/hal -Wshadow -o $@ nxdnEngineTest.c $(CORE)/nxdn/nxdn_engine.c $(CORE)/air/air_voice.c $(NXDN) $(CORE)/nxdn/nxdn_scramble.c $(CORE)/dmr/ambe/ambeFec.c $(CORE)/air/air_session.c $(CORE)/air/air_framer.c $(CORE)/air/air_softmodem.c $(FEC) -lm
# The same with NXDN's receive filter in the soft modem (AIR_SOFTMODEM_NXDN_RX), as the boards that turn it on build
TESTS   += nxdnEngineTestNxdnRx
nxdnEngineTestNxdnRx: nxdnEngineTest.c $(CORE)/nxdn/nxdn_engine.c $(CORE)/air/air_voice.c $(NXDN) $(CORE)/nxdn/nxdn_scramble.c $(CORE)/dmr/ambe/ambeFec.c $(wildcard $(CORE)/nxdn/*.h) $(CORE)/air/air_session.c $(CORE)/air/air_framer.c $(CORE)/air/air_softmodem.c $(FEC)
	$(CC) $(CFLAGS) -DCONFIG_NXDN_SCRAMBLER=1 -DAIR_SOFTMODEM_NXDN_RX=1 -I$(ROOT)/hal -Wshadow -o $@ nxdnEngineTest.c $(CORE)/nxdn/nxdn_engine.c $(CORE)/air/air_voice.c $(NXDN) $(CORE)/nxdn/nxdn_scramble.c $(CORE)/dmr/ambe/ambeFec.c $(CORE)/air/air_session.c $(CORE)/air/air_framer.c $(CORE)/air/air_softmodem.c $(FEC) -lm
# YSF frames, their FEC, calls through the framer and the engine on two made-up providers (core/ysf)
YSF     := $(CORE)/ysf/ysf_frame.c $(CORE)/ysf/ysf_vw.c $(CORE)/ysf/ysf_rx.c $(CORE)/ysf/ysf_call.c $(CORE)/ysf/ysf_id.c $(CORE)/ysf/ysf_wx.c $(CORE)/ysf/ysf_pos.c
TESTS   += ysfTest
ysfTest: ysfTest.c fuzz.h ../vectors/ysf-vw-vd1.txt $(YSF) $(CORE)/ysf/ysf_engine.c $(CORE)/air/air_voice.c $(wildcard $(CORE)/ysf/*.h) $(CORE)/air/air_session.c $(CORE)/air/air_framer.c $(FEC) $(CORE)/dmr/ambe/ambeFec.c
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_YSF=1 -DCONFIG_YSF_VW=1 -DCONFIG_YSF_POSITION=1 -o $@ ysfTest.c $(YSF) $(CORE)/ysf/ysf_engine.c $(CORE)/air/air_voice.c $(CORE)/air/air_session.c $(CORE)/air/air_framer.c $(FEC) $(CORE)/dmr/ambe/ambeFec.c

# M17 frames and addresses (core/m17), against libm17's vectors
M17     := $(CORE)/m17/m17_frame.c $(CORE)/m17/m17_addr.c
TESTS   += m17Test
m17Test: m17Test.c ../vectors/m17-frames.txt $(M17) $(wildcard $(CORE)/m17/*.h) $(FEC)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ m17Test.c $(M17) $(FEC)
# M17 receive: the call layer and the engine through the framer and the session, on a made-up provider
M17RX   := $(CORE)/m17/m17_call.c $(CORE)/m17/m17_engine.c $(CORE)/air/air_voice.c $(CORE)/air/air_session.c $(CORE)/air/air_framer.c
TESTS   += m17EngineTest
m17EngineTest: m17EngineTest.c $(M17) $(M17RX) $(wildcard $(CORE)/m17/*.h) $(FEC)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ m17EngineTest.c $(M17) $(M17RX) $(FEC) -lm
# M17 transmit: the call layer's frames against the specification's layout, then two engines on made-up providers
TESTS   += m17TxTest
m17TxTest: m17TxTest.c $(M17) $(M17RX) $(wildcard $(CORE)/m17/*.h) $(FEC)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ m17TxTest.c $(M17) $(M17RX) $(FEC) -lm

# D-STAR DV receive (core/dstar): the header against DM32-nxdn-p25's encoder and through bit errors, the stream, D-PRS,
# the mbe2400 frame in D-STAR's channel order
DSTAR   := $(CORE)/dstar/dstar_frame.c $(CORE)/dstar/dstar_stream.c $(CORE)/dstar/dstar_data.c
TESTS   += dstarTest
dstarTest: dstarTest.c $(DSTAR) $(wildcard $(CORE)/dstar/*.h) $(FEC) $(APRSLIB) $(NMEALIB) $(CORE)/mbe/mbe2400_frame.c
	$(CC) $(CFLAGS) -Wshadow -DCONFIG_APRS=1 -DCONFIG_POSITION=1 -o $@ dstarTest.c $(DSTAR) $(FEC) $(APRSLIB) $(NMEALIB) \
		$(CORE)/mbe/mbe2400_frame.c -lm
# D-STAR receive: the engine through the framer and the session, whole transmissions on a made-up provider
TESTS   += dstarEngineTest
DSTARRX := $(CORE)/dstar/dstar_frame.c $(CORE)/dstar/dstar_stream.c $(CORE)/dstar/dstar_engine.c $(CORE)/dstar/dstar_tx.c \
	$(CORE)/air/air_voice.c \
	$(CORE)/air/air_session.c $(CORE)/air/air_framer.c
dstarEngineTest: dstarEngineTest.c $(DSTARRX) $(wildcard $(CORE)/dstar/*.h) $(FEC)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ dstarEngineTest.c $(DSTARRX) $(FEC) -lm
# D-STAR transmit: the call layer read back by the receive side's decoders, then two engines on made-up providers
TESTS   += dstarTxTest
dstarTxTest: dstarTxTest.c $(DSTARRX) $(CORE)/dstar/dstar_data.c $(wildcard $(CORE)/dstar/*.h) \
             $(FEC) $(APRSLIB) $(NMEALIB)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_APRS=1 -DCONFIG_POSITION=1 -DCONFIG_P25=1 -DCONFIG_DSTAR=1 -o $@ dstarTxTest.c $(DSTARRX) \
		$(CORE)/dstar/dstar_data.c $(CORE)/mbe/mbe_tab.c $(FEC) $(APRSLIB) $(NMEALIB) -lm

# M17 voice and the Codec 2 benchmark (core/m17), on codec2-fixed-point: this tree's submodule, else
# RFOUNDRY_THIRD_PARTY's (docs/dev/building.md "Worktrees")
C2      := $(if $(wildcard $(ROOT)/third_party/codec2-fixed-point/src/codec2_fxp.c),$(ROOT)/third_party,$(RFOUNDRY_THIRD_PARTY))/codec2-fixed-point
C2SRC   := $(addprefix $(C2)/src/,analysis.c codec2_fxp.c delta_lsp_cb.c fxp_analysis_tables.c fxp_fft.c \
	fxp_fft_tables.c fxp_lpc_tables.c fxp_lpcspec.c fxp_math.c fxp_math_tables.c fxp_nlp_tables.c fxp_rdft.c interp.c \
	lpc.c nlp.c quantise.c synthesis.c)
# Codec 2 3200 against the reference coder's frames and levels (codec2_ref.h, docs/crucible/codec2-reference-match.md)
TESTS   += codec2RefTest
codec2RefTest: codec2RefTest.c codec2_ref.h ../data/voice/test_transmission.pcm ../data/voice/ten_second_countdown.pcm $(C2SRC)
	$(CC) $(CFLAGS) -O2 -I$(C2)/include -o $@ codec2RefTest.c $(C2SRC) -lm

M17V    := $(CORE)/m17/m17_voice.c $(CORE)/m17/m17_bench.c
TESTS   += m17VoiceTest m17VoiceAgc2Test m17VoiceAgc2NoDeessTest
m17VoiceTest: m17VoiceTest.c ../data/voice/test_transmission.pcm $(M17V) $(CORE)/audio/rx_agc.c $(wildcard $(CORE)/m17/*.h) $(C2SRC)
	$(CC) $(CFLAGS) -O2 -DCONFIG_M17=1 -DCONFIG_M17_TX_CAPTURE=1 -I$(C2)/include -I$(ROOT)/hal -o $@ m17VoiceTest.c $(M17V) $(CORE)/audio/rx_agc.c $(C2SRC) -lm
m17VoiceAgc2Test: m17VoiceTest.c ../data/voice/test_transmission.pcm $(M17V) $(CORE)/dsp/tx_voice_stage.c $(C2SRC)
	$(CC) $(CFLAGS) -O2 -DCONFIG_M17=1 -DCONFIG_M17_TX_CAPTURE=1 -DCONFIG_TX_MIC_LIMITER=1 -DCONFIG_TX_DC_BLOCK=1 -DCONFIG_TX_AGC2=1 -DCONFIG_TX_DEESS=1 -I$(C2)/include -I$(ROOT)/hal -o $@ m17VoiceTest.c $(M17V) $(CORE)/dsp/tx_voice_stage.c $(CORE)/audio/rx_agc.c $(C2SRC) -lm
m17VoiceAgc2NoDeessTest: m17VoiceTest.c ../data/voice/test_transmission.pcm $(M17V) $(CORE)/dsp/tx_voice_stage.c $(C2SRC)
	$(CC) $(CFLAGS) -O2 -DCONFIG_M17=1 -DCONFIG_M17_TX_CAPTURE=1 -DCONFIG_TX_MIC_LIMITER=1 -DCONFIG_TX_DC_BLOCK=1 -DCONFIG_TX_AGC2=1 -I$(C2)/include -I$(ROOT)/hal -o $@ m17VoiceTest.c $(M17V) $(CORE)/dsp/tx_voice_stage.c $(CORE)/audio/rx_agc.c $(C2SRC) -lm

# The MBE synthesis core and the full-rate voice decoder on it (core/mbe), against golden vectors
MBE2400 := $(wildcard $(CORE)/mbe/mbe2400*.c)
MBE     := $(filter-out $(MBE2400),$(wildcard $(CORE)/mbe/*.c))
TESTS   += mbeTest
mbeTest: mbeTest.c $(MBE) $(wildcard $(CORE)/mbe/*.h) $(CORE)/dsp/fxp.h
	$(CC) $(CFLAGS) -Wshadow -o $@ mbeTest.c $(MBE) -lm

# The 2400 bit/s front end (core/mbe/mbe2400*): its frame, FEC and quantizer, and the test voice set through it
TESTS   += mbe2400Test
mbe2400Test: mbe2400Test.c $(MBE) $(MBE2400) $(FEC) $(wildcard $(CORE)/mbe/*.h) $(CORE)/dsp/fxp.h
	$(CC) $(CFLAGS) -Wshadow -DCONFIG_MBE2400=1 -o $@ mbe2400Test.c $(MBE) $(MBE2400) $(FEC) -lm

# The full-rate voice encoder (core/mbe): the quantizer against the dequantizer
TESTS   += imbeEncTest
imbeEncTest: imbeEncTest.c $(MBE) $(wildcard $(CORE)/mbe/*.h) $(CORE)/dsp/fxp.h
	$(CC) $(CFLAGS) -Wshadow -o $@ imbeEncTest.c $(MBE) -lm

# The test voice set's full-rate frames (tests/data/voice): the speech through the encoder above. The run checks the
# committed .imbe still matches; make voice-data writes it again, and the decoded WAV beside it
VOICE   := $(ROOT)/tests/data/voice
VOICE_SETS := test_transmission ten_second_countdown
TESTS   += imbeVoiceGen
imbeVoiceGen: imbeVoiceGen.c $(MBE) $(wildcard $(CORE)/mbe/*.h) $(CORE)/dsp/fxp.h
	$(CC) $(CFLAGS) -Wshadow -o $@ imbeVoiceGen.c $(MBE) -lm

voice-data: imbeVoiceGen
	for v in $(VOICE_SETS); do ./imbeVoiceGen $(VOICE)/$$v.pcm $(VOICE)/$$v.imbe $(VOICE)/$${v}_imbe_decoded.wav || exit 1; done
.PHONY: voice-data
# The receive-only P25 trunking follower (CONFIG_P25_TRUNK): its signaling, and whole systems through the soft modem
TESTS   += p25TrunkTest
P25TRUNK := $(CORE)/p25/p25_tsbk.c $(CORE)/p25/p25_follow.c $(CORE)/p25/p25_engine.c $(CORE)/air/air_session.c \
            $(CORE)/air/air_framer.c $(CORE)/air/air_softmodem.c $(P25) $(FEC) $(RXSEEN)
p25TrunkTest: p25TrunkTest.c $(P25TRUNK) $(wildcard $(CORE)/p25/*.h) $(wildcard $(CORE)/air/*.h) $(ROOT)/hal/hal_air.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_AIR=1 -DCONFIG_P25=1 -DCONFIG_P25_TRUNK=1 -DCONFIG_P25_PHASE2=1 -DCONFIG_DMR=1 -o $@ p25TrunkTest.c $(P25TRUNK) -lm

# P25 Phase 2 outbound receive (CONFIG_P25_PHASE2): its codes against the standard, whole channels into the engine
TESTS   += p25p2Test
P25P2   := $(wildcard $(CORE)/p25/p25p2*.c) $(CORE)/air/air_framer.c $(CORE)/air/air_softmodem.c $(CORE)/dmr/ambe/ambeFec.c $(CORE)/p25/p25_tsbk.c \
           $(P25) $(FEC) $(RXSEEN)
p25p2Test: p25p2Test.c $(P25P2) $(wildcard $(CORE)/p25/*.h) $(wildcard $(CORE)/air/*.h) $(ROOT)/hal/hal_air.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_AIR=1 -DCONFIG_P25=1 -DCONFIG_P25_TRUNK=1 -DCONFIG_P25_PHASE2=1 -DCONFIG_DMR=1 -o $@ p25p2Test.c $(P25P2) -lm

# The P25 voice path: engine frames through the full-rate decoder to PCM blocks (core/p25/p25Voice.c)
TESTS   += p25VoiceTest p25Voice2400Test p25VoiceCodecTest p25VoiceLevelTest p25VoiceAgc2Test p25VoiceAgc2NoDeessTest p25Voice2400Agc2Test p25VoiceParrotTest p25ViewTest txLevelTest micMeterTest micAutoTest noiseFloorTest sharedCodeTest sharedCodeTestNoMbe
p25VoiceLevelTest: $(CORE)/dsp/rumble_filter.h $(CORE)/audio/rx_agc.c $(CORE)/audio/rx_agc.h $(CORE)/dsp/speech_meter.h $(CORE)/dsp/mic_gain.h $(CORE)/p25/p25_parrot.h $(CORE)/dsp/dc_block.h p25VoiceTest.c $(CORE)/p25/p25Voice.c $(CORE)/p25/p25Voice.h $(CORE)/dsp/tx_level.h $(MBE)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_P25=1 -DCONFIG_P25_RX_SMOOTHING=1 -DCONFIG_P25_TX_AGC=1 -DCONFIG_TX_DC_BLOCK=1 -DCONFIG_TX_RUMBLE_FILTER=1 -DCONFIG_TX_MIC_LIMITER=1 -DCONFIG_P25_PARROT=1 -o $@ $(CORE)/audio/rx_agc.c p25VoiceTest.c $(CORE)/p25/p25Voice.c $(MBE) -lm
p25VoiceAgc2Test: p25VoiceTest.c $(CORE)/p25/p25Voice.c $(CORE)/dsp/tx_voice_stage.c $(MBE)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_P25=1 -DCONFIG_P25_TX_AGC=1 -DCONFIG_TX_DC_BLOCK=1 -DCONFIG_TX_MIC_LIMITER=1 -DCONFIG_TX_AGC2=1 -DCONFIG_TX_DEESS=1 -o $@ $(CORE)/audio/rx_agc.c p25VoiceTest.c $(CORE)/p25/p25Voice.c $(CORE)/dsp/tx_voice_stage.c $(MBE) -lm
p25VoiceAgc2NoDeessTest: p25VoiceTest.c $(CORE)/p25/p25Voice.c $(CORE)/dsp/tx_voice_stage.c $(MBE)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_P25=1 -DCONFIG_P25_TX_AGC=1 -DCONFIG_TX_DC_BLOCK=1 -DCONFIG_TX_MIC_LIMITER=1 -DCONFIG_TX_AGC2=1 -o $@ $(CORE)/audio/rx_agc.c p25VoiceTest.c $(CORE)/p25/p25Voice.c $(CORE)/dsp/tx_voice_stage.c $(MBE) -lm
p25Voice2400Agc2Test: p25VoiceTest.c $(CORE)/p25/p25Voice.c $(CORE)/dsp/tx_voice_stage.c $(MBE) $(MBE2400) $(FEC)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_P25=1 -DCONFIG_MBE2400=1 -DCONFIG_DSTAR=1 -DCONFIG_DSTAR_TX=1 -DCONFIG_P25_TX_AGC=1 -DCONFIG_TX_DC_BLOCK=1 -DCONFIG_TX_MIC_LIMITER=1 -DCONFIG_TX_AGC2=1 -DCONFIG_TX_DEESS=1 -o $@ $(CORE)/audio/rx_agc.c p25VoiceTest.c $(CORE)/p25/p25Voice.c $(CORE)/dsp/tx_voice_stage.c $(MBE) $(MBE2400) $(FEC) -lm
# Diagnostic leveling remains available with transmit AGC and DC removal compiled out.
p25VoiceParrotTest: $(CORE)/audio/rx_agc.c $(CORE)/audio/rx_agc.h $(CORE)/dsp/speech_meter.h $(CORE)/dsp/mic_gain.h $(CORE)/dsp/dc_block.h p25VoiceTest.c $(CORE)/p25/p25Voice.c $(CORE)/p25/p25Voice.h $(CORE)/p25/p25_parrot.h $(CORE)/dsp/tx_level.h $(MBE)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_P25=1 -DCONFIG_P25_TX_AGC=0 -DCONFIG_TX_MIC_LIMITER=1 -DCONFIG_TX_DC_BLOCK=0 -DCONFIG_P25_PARROT=1 -o $@ $(CORE)/audio/rx_agc.c p25VoiceTest.c $(CORE)/p25/p25Voice.c $(MBE) -lm
digitalAgcTest: digitalAgcTest.c $(CORE)/radio/digital_agc.h $(CORE)/audio/rx_agc.c $(CORE)/audio/rx_agc.h $(CORE)/dsp/tx_level.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_RX_AGC=1 '-DBOARDS_DIR="$(ROOT)/boards"' -o $@ digitalAgcTest.c $(CORE)/audio/rx_agc.c -lm
noiseFloorTest: noiseFloorTest.c $(CORE)/radio/noise_floor.h
	$(CC) $(CFLAGS) -Wshadow -o $@ noiseFloorTest.c
micMeterTest: micMeterTest.c $(CORE)/dsp/mic_meter.h $(CORE)/dsp/dc_block.h $(CORE)/dsp/speech_meter.h
	$(CC) $(CFLAGS) -Wshadow -o $@ micMeterTest.c -lm
micAutoTest: micAutoTest.c $(CORE)/audio/mic_auto.c $(CORE)/audio/mic_auto.h $(CORE)/dsp/speech_meter.h $(ROOT)/hal/hal_radio.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_TX_MIC_LIMITER=1 -DCONFIG_MIC_AUTO=1 -o $@ micAutoTest.c $(CORE)/audio/mic_auto.c -lm
# Code shared to save flash gives the same bits: the APRS modem on the MBE core's sine table (and on its own, the MBE
# core off), the AMBE Golay codes on core/fec's decoder
SHARED  := $(CORE)/aprs/afsk.c $(CORE)/aprs/hdlc.c $(CORE)/aprs/ax25.c $(CORE)/dmr/ambe/ambeFec.c
sharedCodeTest: sharedCodeTest.c $(SHARED) $(CORE)/mbe/mbe_tab.c $(CORE)/fec/golay_fix.h
	$(CC) $(CFLAGS) -O2 -Wshadow -DCONFIG_P25=1 -o $@ sharedCodeTest.c $(SHARED) $(CORE)/mbe/mbe_tab.c -lm
sharedCodeTestNoMbe: sharedCodeTest.c $(SHARED) $(CORE)/fec/golay_fix.h
	$(CC) $(CFLAGS) -O2 -Wshadow -DCONFIG_P25=0 -o $@ sharedCodeTest.c $(SHARED) -lm

txLevelTest: txLevelTest.c $(CORE)/dsp/dc_block.h $(CORE)/dsp/tx_level.h $(CORE)/dsp/mic_gain.h
	$(CC) $(CFLAGS) -Wshadow -o $@ txLevelTest.c -lm
# The same with the 2400 bit/s decoder D-STAR's voice takes (p25VoiceBegin2400)
p25Voice2400Test: $(CORE)/audio/rx_agc.c p25VoiceTest.c $(CORE)/p25/p25Voice.c $(CORE)/p25/p25Voice.h $(MBE) $(MBE2400) $(FEC) $(wildcard $(CORE)/mbe/*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_P25=1 -DCONFIG_MBE2400=1 -DCONFIG_DSTAR=1 -DCONFIG_DSTAR_TX=1 -o $@ $(CORE)/audio/rx_agc.c p25VoiceTest.c $(CORE)/p25/p25Voice.c $(MBE) $(MBE2400) $(FEC) -lm

p25VoiceTest: $(CORE)/audio/rx_agc.c $(CORE)/audio/rx_agc.h $(CORE)/dsp/speech_meter.h $(CORE)/dsp/mic_gain.h $(CORE)/dsp/tx_level.h $(CORE)/dsp/dc_block.h p25VoiceTest.c $(CORE)/p25/p25Voice.c $(CORE)/p25/p25Voice.h $(MBE) $(wildcard $(CORE)/mbe/*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_P25=1 -o $@ $(CORE)/audio/rx_agc.c p25VoiceTest.c $(CORE)/p25/p25Voice.c $(MBE) -lm
P25VIEW := p25ViewTest.c $(CORE)/debuglink/debuglink_view_p25.c $(CORE)/debuglink/dl_fmt.c
p25ViewTest: $(P25VIEW) $(wildcard $(CORE)/debuglink/*.h) $(CORE)/p25/p25Voice.h $(CORE)/p25/p25_parrot.h \
             $(CORE)/radio/radio_p25.h $(CORE)/settings/settings.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_P25=1 -DCONFIG_TX_DC_BLOCK=0 -DCONFIG_P25_PARROT=1 -o $@ $(P25VIEW)

# The fixed-point kernels the signal code shares (core/dsp/fxp.h)
TESTS   += fxpTest
fxpTest: fxpTest.c $(CORE)/dsp/fxp.h
	$(CC) $(CFLAGS) -Wshadow -o $@ fxpTest.c

# The soft modem's receiver on a modeled tap, alone and under the framer and the P25 receive hooks
TESTS   += airSoftmodemTest
airSoftmodemTest: airSoftmodemTest.c $(CORE)/air/air_softmodem.c $(CORE)/air/air_softmodem.h $(CORE)/radio/tones.c $(CORE)/dsp/fxp.h $(CORE)/air/air_framer.c $(P25) $(FEC) $(ROOT)/hal/hal_baseband.h $(M17) $(CORE)/m17/m17_call.c $(wildcard $(CORE)/m17/*.h) $(CORE)/dstar/dstar_air.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_AIR=1 -DCONFIG_AIR_RX_ADAPT=1 -DCONFIG_M17=1 -o $@ airSoftmodemTest.c $(CORE)/air/air_softmodem.c $(CORE)/radio/tones.c $(CORE)/air/air_framer.c $(P25) $(FEC) $(M17) $(CORE)/m17/m17_call.c -lm
# The soft modem's transmitter against floating point pulses, and sent through it to its receiver
TESTS   += airSoftmodemTxTest
airSoftmodemTxTest: airSoftmodemTxTest.c $(CORE)/air/air_softmodem_tx.c $(CORE)/air/air_softmodem.c $(CORE)/air/air_softmodem.h $(CORE)/dsp/fxp.h $(CORE)/air/air_framer.c $(P25) $(NXDN) $(FEC) $(ROOT)/hal/hal_baseband.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ airSoftmodemTxTest.c $(CORE)/air/air_softmodem_tx.c $(CORE)/air/air_softmodem.c $(CORE)/air/air_framer.c $(P25) $(NXDN) $(FEC) -lm
TESTS   += airTapTest
airTapTest: airTapTest.c $(CORE)/air/air_tap.c $(CORE)/air/air_tap.h $(CORE)/air/air_softmodem.c $(CORE)/air/air_softmodem_tx.c $(CORE)/air/air_softmodem.h $(CORE)/air/air_framer.c $(CORE)/air/air_session.c $(P25) $(NXDN) $(FEC) $(ROOT)/hal/hal_baseband.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ airTapTest.c $(CORE)/air/air_tap.c $(CORE)/air/air_softmodem.c $(CORE)/air/air_softmodem_tx.c $(CORE)/air/air_framer.c $(CORE)/air/air_session.c $(P25) $(NXDN) $(FEC) -lm

airFramerTest: airFramerTest.c $(CORE)/air/air_framer.c $(CORE)/air/air_framer.h $(CORE)/air/air_syms.h $(ROOT)/hal/hal_air.h
	$(CC) $(CFLAGS) -Wshadow -o $@ airFramerTest.c $(CORE)/air/air_framer.c

TESTS   += airQueueTest
airQueueTest: airQueueTest.c fuzz.h $(CORE)/dmr/dmrAirQueue.c $(CORE)/dmr/dmrAirQueue.h $(DATA) $(FRAME)
	$(CC) $(CFLAGS) -Wshadow -o $@ airQueueTest.c $(CORE)/dmr/dmrAirQueue.c $(DATA) $(FRAME)

# Signaling tones: which outputs sound where, the presets and the sample generator
TESTS   += sigToneTest
sigToneTest: sigToneTest.c $(CORE)/radio/sigtone.c $(CORE)/radio/sigtone.h $(CORE)/radio/beep.c $(CORE)/radio/beep.h
	$(CC) $(CFLAGS) -Wshadow -I$(ROOT)/hal -o $@ sigToneTest.c $(CORE)/radio/sigtone.c $(CORE)/radio/beep.c

# Tables of settings-area keys (core/codeplug/codeplug_keys.c) and the radio core's (core/radio/radio_keys.h): lookup,
# the types and ranges, apply, write-back
TESTS   += radioKeysTest
radioKeysTest: radioKeysTest.c $(CORE)/codeplug/codeplug_keys.c $(CORE)/codeplug/codeplug_keys.h $(CORE)/radio/radio_keys.h \
               $(CORE)/codeplug/codeplug_kv.h $(CORE)/dmr/dmrDataService.h
	$(CC) $(CFLAGS) $(CORE_HAL) -o $@ radioKeysTest.c $(CORE)/codeplug/codeplug_keys.c

# The zone share record and messages (docs/spec/zone-share.md): round trip, malformed input, fragments, fuzzing
TESTS   += zoneShareSvcTest
zoneShareSvcTest: zoneShareSvcTest.c $(CORE)/dmr/zoneShareSvc.c $(CORE)/dmr/zone_share_api.h $(CORE)/dmr/zoneShare.c \
		$(CORE)/dmr/zoneShare.h $(CORE)/dmr/dmrAirQueue.c $(CORE)/dmr/dmrAirQueue.h $(DATA) $(FRAME)
	$(CC) $(CFLAGS) -Wshadow -o $@ zoneShareSvcTest.c $(CORE)/dmr/zoneShareSvc.c $(CORE)/dmr/zoneShare.c \
		$(CORE)/dmr/dmrAirQueue.c $(DATA) $(FRAME)

TESTS   += zoneShareTest zoneShareModesTest
# (without a mode that has systems: a share then carries no modes part)
zoneShareTest: zoneShareTest.c fuzz.h $(CORE)/dmr/zoneShare.c $(CORE)/dmr/zoneShare.h
	$(CC) $(CFLAGS) -Wshadow -DCONFIG_DMR_TRUNK=0 -o $@ zoneShareTest.c $(CORE)/dmr/zoneShare.c
# The same with the modes part (CONFIG_ZONE_SHARE_MODES: channels of a kind and their systems)
zoneShareModesTest: zoneShareTest.c fuzz.h $(CORE)/dmr/zoneShare.c $(CORE)/dmr/zoneShare.h
	$(CC) $(CFLAGS) -Wshadow -DCONFIG_AIR=1 -DCONFIG_P25=1 -o $@ zoneShareTest.c $(CORE)/dmr/zoneShare.c

dmrPrivacyTest: dmrPrivacyTest.c $(CORE)/dmr/dmrPrivacy.c $(CORE)/dmr/dmrPrivacy.h $(CORE)/dmr/ambe/ambeFec.c
	$(CC) $(CFLAGS) -o $@ dmrPrivacyTest.c $(CORE)/dmr/dmrPrivacy.c $(CORE)/dmr/ambe/ambeFec.c

# The single frequency repeater's generic logic (with BPTC for the idle message)
SFRSRC  := sfrTest.c $(CORE)/dmr/sfr.c $(DATA) $(FRAME)

sfrTest: $(SFRSRC) $(CORE)/dmr/sfr.h
	$(CC) $(CFLAGS) -DHAS_SFR -o $@ $(SFRSRC)

# APRS protocol layers (AX.25, HDLC, AFSK, KISS, formats, NMEA and its satellites, beacon triggers, iGate rules)
TESTS   += aprsTest
NMEALIB := $(CORE)/position/nmea.c $(CORE)/position/nmea_sky.c
POSLIB  := $(CORE)/position/position.c $(CORE)/position/maidenhead.c $(NMEALIB) $(CORE)/clock/clock.c $(CORE)/clock/utc.c
APRSLIB := $(CORE)/aprs/ax25.c $(CORE)/aprs/hdlc.c $(CORE)/aprs/afsk.c $(CORE)/aprs/kiss.c $(CORE)/aprs/aprs_fmt.c \
           $(CORE)/aprs/aprs_beacon.c $(CORE)/aprs/aprs_igate.c

aprsTest: aprsTest.c $(APRSLIB) $(NMEALIB) $(wildcard $(CORE)/aprs/*.h)
	$(CC) $(CFLAGS) -o $@ aprsTest.c $(APRSLIB) $(NMEALIB) -lm

# The MDC-1200 burst (core/mdc): CRC and frame, and the encoder through the 1200 baud modulator into the decoder at
# each receive rate a board gives
TESTS   += mdc1200Test
# The debug link's mdc.* keys, built with send and decode, send only, and neither
MDCVIEW := mdcViewTest.c $(CORE)/debuglink/debuglink_view_mdc.c $(CORE)/debuglink/dl_fmt.c
TESTS   += mdcViewTest mdcViewTxTest mdcViewOffTest
mdcViewTest: $(MDCVIEW) $(wildcard $(CORE)/debuglink/*.h) $(CORE)/radio/radio.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_MDC1200=1 -DCONFIG_MDC1200_RX=1 -o $@ $(MDCVIEW)
mdcViewTxTest: $(MDCVIEW) $(wildcard $(CORE)/debuglink/*.h) $(CORE)/radio/radio.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_MDC1200=1 -DCONFIG_MDC1200_RX=0 -o $@ $(MDCVIEW)
mdcViewOffTest: $(MDCVIEW) $(wildcard $(CORE)/debuglink/*.h) $(CORE)/radio/radio.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_MDC1200=0 -DCONFIG_MDC1200_RX=0 -o $@ $(MDCVIEW)
mdc1200Test: mdc1200Test.c $(CORE)/mdc/mdc1200.c $(CORE)/mdc/mdc1200.h $(APRSLIB) $(CORE)/aprs/afsk.h
	$(CC) $(CFLAGS) -o $@ mdc1200Test.c $(CORE)/mdc/mdc1200.c $(APRSLIB) -lm
# UTM from a position, against PROJ (core/position/utm.c)
TESTS   += utmTest
utmTest: utmTest.c $(CORE)/position/utm.c $(CORE)/position/utm.h
	$(CC) $(CFLAGS) -DCONFIG_GPS_UTM=1 -o $@ utmTest.c $(CORE)/position/utm.c
run: run-utm
run-utm: utmTest
	./utmTest

# Maidenhead locators (core/position/maidenhead.c)
TESTS   += maidenheadTest
maidenheadTest: maidenheadTest.c $(CORE)/position/maidenhead.c $(CORE)/position/maidenhead.h
	$(CC) $(CFLAGS) -o $@ maidenheadTest.c $(CORE)/position/maidenhead.c
run: run-maidenhead
run-maidenhead: maidenheadTest
	./maidenheadTest

run: $(TESTS)
	./spkAuxTest
	./spkAuxTestMux
	./dmrFecTest
	./dmrSoftBptcTest
	./dmrSoftCombTest
	./dmrDataTest > dmrDataTest.out; status=$$?; grep -E "^(FAIL|# (PASSED|FAILED))" dmrDataTest.out; exit $$status
	./dmrDataServiceTest
	./dmrDataServiceTestNoTms
	./hotspotDataTest
	./hotspotUplinkTest
	./dmrPrivacyTest
	./lrrpTest
	./airQueueTest
	$(call summary,fecTest)
	./airFramerTest
	./p25Test
	./fxpTest
	$(call summary,mbeTest)
	$(call summary,imbeEncTest)
	$(call summary,mbe2400Test)
	for v in $(VOICE_SETS); do ./imbeVoiceGen --check $(VOICE)/$$v.pcm $(VOICE)/$$v.imbe || exit 1; done
	$(call summary,airSoftmodemTest)
	$(call summary,airSoftmodemTxTest)
	$(call summary,airTapTest)
	./p25EngineTest
	$(call summary,nxdnTest)
	$(call summary,nxdnEngineTest)
	$(call summary,nxdnEngineTestNxdnRx)
	$(call summary,ysfTest)
	$(call summary,dstarTest)
	$(call summary,dstarEngineTest)
	$(call summary,dstarTxTest)
	$(call summary,m17Test)
	$(call summary,m17EngineTest)
	$(call summary,m17TxTest)
	$(call summary,m17VoiceTest)
	$(call summary,m17VoiceAgc2Test)
	$(call summary,m17VoiceAgc2NoDeessTest)
	$(call summary,codec2RefTest)
	./p25TrunkTest
	./p25p2Test
	./p25VoiceTest
	./p25Voice2400Test
	./p25VoiceLevelTest
	./p25VoiceAgc2Test
	./p25VoiceAgc2NoDeessTest
	./p25Voice2400Agc2Test
	./p25VoiceCodecTest
	./p25VoiceParrotTest
	./p25ViewTest
	./txLevelTest
	./micMeterTest
	./micAutoTest
	./noiseFloorTest
	./sharedCodeTest
	./sharedCodeTestNoMbe
	./hrc6000AirTest
	./radioKeysTest
	./zoneShareTest
	./zoneShareModesTest
	./zoneShareSvcTest
	./ipGatewayTest
	./ipGatewayTest16
	./ipGatewayTestShared
	./ipGatewayTestAir440
	./sfrTest
	./aprsTest
	./mdc1200Test
	./mdcViewTest
	./mdcViewTxTest
	./mdcViewOffTest
	$(PYTHON) satelliteTleTest.py
ifneq ($(TSHARK),)
	@# Independent check of the frames the gateway sent: no malformed packets or bad checksums
	@for f in ipGatewayTest.pcap ipGatewayTest16.pcap ipGatewayTestShared.pcap ipGatewayTestAir440.pcap; do "$(TSHARK)" -r $$f -o ip.check_checksum:TRUE -o udp.check_checksum:TRUE -z expert,note -q; done > ipGatewayTest.expert
	@# The fragmentation needed replies are ICMP errors by type (tshark's note "Type indicates an error"): expected
	@if grep -v -E "ICMP +Type indicates an error" ipGatewayTest.expert | grep -q -i -E "malformed|bad|incorrect|error"; then echo "# tshark found problems"; cat ipGatewayTest.expert; exit 1; else echo "# tshark: no malformed packets or bad checksums"; fi
endif

clean:
	rm -f mdnsTest.pcap tftpTest.pcap netTest.expert hrc7000_test_slot.bin codec_desc_test.bin codec_desc_md380.bin \
		codec_desc_md9600.bin codec_desc_md9600own.bin
	rm -rf gen voice_fixture
	rm -f $(TESTS) *.out ipGatewayTest.pcap ipGatewayTest16.pcap ipGatewayTestShared.pcap ipGatewayTestAir440.pcap \
		ipGatewayTest.expert
	rm -rf *.dSYM out
	rm -f *.gcda *.gcno

.PHONY: all run clean

# The radio core's state machine and the input gesture engine, against a fake board and codeplug (no RTOS)
CORE_HAL := -I$(ROOT)/hal -Wshadow
TESTS   += radioCoreTest inputTest switchFollowTest quadratureTest serialmicTest anytoneMicTest btAtTest

# A Tier III trunked system on the radio (radio_sm.c's trunk block): the engine and what it reads PDUs with
T3RADIO := $(CORE)/radio/radio_trunk.c $(CORE)/radio/radio_trunk_cp.c $(CORE)/codeplug/codeplug_tag.c $(CORE)/codeplug/codeplug_records.c \
           $(CORE)/dmr/trunk/t3_ms.c $(CORE)/dmr/trunk/t3_pdu.c $(CORE)/dmr/trunk/t3_sys.c \
           $(CORE)/dmr/trunk/t3_plan.c sim/codeplug_copy_stub.c $(RXSEEN)
# With the DMR call stack, the AMBE voice glue and the simulated modem behind board.dmr
RFEAT   := $(CORE)/radio/scan.c $(CORE)/radio/beep.c $(CORE)/radio/spk_aux.c $(CORE)/radio/sigtone.c $(CORE)/radio/battery.c $(CORE)/radio/roam.c $(CORE)/radio/radio_am.c $(CORE)/radio/radio_bcast.c \
           $(CORE)/radio/vibe.c $(CORE)/radio/mic_gain.c $(CORE)/radio/ref_trim.c $(CORE)/radio/speaker_out.c $(CORE)/radio/pa_keyup.c $(CORE)/codeplug/codeplug_talk.c $(CORE)/codeplug/zone_shift.c \
           $(CORE)/codeplug/zone_settle.c \
           $(CORE)/radio/radio_sfr.c $(CORE)/radio/radio_cwid.c $(CORE)/radio/tx_limit.c $(CORE)/radio/tone_search.c $(CORE)/radio/mode_search.c $(T3RADIO)
RCORE   := $(CORE)/audio/rx_agc.c $(CORE)/audio/mic_test.c radioCoreTest.c $(CORE)/radio/radio_sm.c $(CORE)/codeplug/codeplug_keys.c $(CORE)/radio/tones.c $(RFEAT) $(CORE)/dmr/call/dmr_call.c $(CORE)/dmr/fec/dmrCach.c \
           $(CORE)/dmr/call/dmr_lc.c $(CORE)/dmr/fec/dmrFec.c $(CORE)/dmr/fec/dmrSoftComb.c $(CORE)/dmr/ambe/ambeVoice.c $(CORE)/dmr/ambe/ambeFec.c \
           $(CORE)/dmr/dmrPrivacy.c $(CORE)/dmr/dmrAes.c $(CORE)/radio/radio_aes.c sim/dmr_sim_modem.c $(CORE)/dmr/dmrData.c $(CORE)/dmr/dmrDataService.c \
           $(CORE)/dmr/dmrLrrp.c $(CORE)/dmr/dmr_emergency.c $(CORE)/radio/morse.c $(CORE)/dmr/zoneShare.c $(CORE)/dmr/zoneShareSvc.c $(CORE)/dmr/dmrAirQueue.c \
           $(CORE)/settings/settings.c $(CORE)/storage/storage.c \
           $(CORE)/radio/radio_hotspot.c $(CORE)/hotspot/mmdvm.c $(CORE)/hotspot/hotspot.c \
           $(CORE)/hotspot/hotspotUplink.c $(CORE)/hotspot/hotspotData.c $(CORE)/hotspot/dmrDataFrame.c \
           $(CORE)/hotspot/hotspotSfr.c $(CORE)/dmr/sfrRunner.c $(CORE)/dmr/sfr.c \
           $(CORE)/ui/ui_svc_radio.c $(CORE)/ui/ui_svc_storage.c $(CORE)/ui/ui_svc_data.c \
           $(CORE)/ui/ui_svc_emergency.c $(CORE)/input/keyassign.c sim/sim_flash.c \
           $(CORE)/debuglink/debuglink_view_radio.c $(CORE)/debuglink/dl_fmt.c $(CORE)/codeplug/zone_edit.c \
           $(CORE)/radio/pa_sweep.c $(CORE)/radio/pa_keyrun.c \
           $(POSLIB) $(CORE)/ui/ui_svc_position.c $(CORE)/ui/i18n.c \
           $(ROOT)/drivers/rf/fd6818/fd6818.c $(ROOT)/drivers/rf/rfbus/rfbus.c $(ROOT)/drivers/rf/subaudio/subaudio.c

radioCoreTest: $(RCORE) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) $(CORE)/dmr/dmrDataService.h \
               $(CORE)/ui/ui_svc.h
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_SFR=1 -DCONFIG_APRS=0 \
		-DCONFIG_SATELLITE_TLE=1 -DCONFIG_MIC_TEST=1 -DCONFIG_SQL_TONE_HOLD=1 -o $@ $(RCORE) -lm

TESTS   += radioCorePaLevelTest
radioCorePaLevelTest: $(RCORE) $(wildcard $(CORE)/radio/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_SFR=1 -DCONFIG_APRS=0 \
		-DCONFIG_SATELLITE_TLE=1 -DCONFIG_MIC_TEST=1 -DCONFIG_SQL_TONE_HOLD=1 -DCONFIG_PA_LEVEL_GUIDE=1 -o $@ $(RCORE) -lm

# The same with the DMR VFO off (CONFIG_VFO_DMR=0): the VFO stays analog and nothing about it changes
TESTS   += radioCoreTestNoVfoDmr
radioCoreTestNoVfoDmr: $(RCORE) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) $(CORE)/dmr/dmrDataService.h \
                       $(CORE)/ui/ui_svc.h
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_SFR=1 -DCONFIG_APRS=0 -DCONFIG_VFO_DMR=0 -o $@ $(RCORE) -lm

# The same with a modem that plays the voice itself (CAP_MODEM_VOICE): the speaker path during a call
TESTS   += radioCoreTestModemVoice
radioCoreTestModemVoice: $(RCORE) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) $(CORE)/dmr/dmrDataService.h \
                         $(CORE)/ui/ui_svc.h
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_SFR=1 -DCONFIG_APRS=0 -DFAKE_MODEM_VOICE=1 -o $@ $(RCORE) -lm
# The same with air band receive off (CONFIG_AM_RX=0)
TESTS   += radioCoreTestNoAm
radioCoreTestNoAm: $(RCORE) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) $(CORE)/dmr/dmrDataService.h \
                   $(CORE)/ui/ui_svc.h
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_SFR=1 -DCONFIG_APRS=0 \
		-DCONFIG_SATELLITE_TLE=1 -DCONFIG_AM_RX=0 -o $@ $(RCORE) -lm

# The same with P25 conventional (CONFIG_P25) and the air interface bench (CONFIG_AIR_RAW): a fake board.air whose far
# end is a second P25 engine, and a vocoder that lends its memory as the HR_C7000 platform's does
TESTS   += radioCoreTestP25
RCP25   := $(RCORE) $(CORE)/radio/radio_p25.c $(CORE)/radio/voice_play.c $(CORE)/p25/p25_engine.c $(CORE)/air/air_session.c $(CORE)/air/air_framer.c \
           $(P25) $(FEC) $(CORE)/p25/p25Voice.c $(MBE) $(CORE)/debuglink/debuglink_view_p25.c $(CORE)/hostlink/build_info.c
radioCoreTestP25: $(RCP25) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) $(CORE)/dmr/dmrDataService.h \
                  $(CORE)/ui/ui_svc.h $(wildcard $(CORE)/p25/*.h) $(wildcard $(CORE)/air/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_SFR=1 -DCONFIG_APRS=0 \
		-DCONFIG_P25=1 -DCONFIG_TX_MIC_LIMITER=1 -DCONFIG_TX_DC_BLOCK=1 -DCONFIG_P25_PARROT=1 -DCONFIG_P25_TX_AGC=1 -DCONFIG_AIR_RAW=1 -DCONFIG_SATELLITE_TLE=1 -DHAL_VOCODER_LEND_BYTES=0x4000 -o $@ $(RCP25) -lm

TESTS   += radioCoreTestP25NoAgc
radioCoreTestP25NoAgc: $(RCP25) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) $(CORE)/dmr/dmrDataService.h \
                  $(CORE)/ui/ui_svc.h $(wildcard $(CORE)/p25/*.h) $(wildcard $(CORE)/air/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_SFR=1 -DCONFIG_APRS=0 \
		-DCONFIG_P25=1 -DCONFIG_TX_MIC_LIMITER=1 -DCONFIG_TX_DC_BLOCK=1 -DCONFIG_P25_PARROT=1 -DCONFIG_P25_TX_AGC=0 -DCONFIG_AIR_RAW=1 -DCONFIG_SATELLITE_TLE=1 -DHAL_VOCODER_LEND_BYTES=0x4000 -o $@ $(RCP25) -lm

# The same without the voice codec (a board with BOARD_NO_PCM): P25 PTT refused; only that test runs
TESTS   += radioCoreTestP25NoCodec
radioCoreTestP25NoCodec: $(RCP25) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) \
                         $(CORE)/dmr/dmrDataService.h $(CORE)/ui/ui_svc.h $(wildcard $(CORE)/p25/*.h) $(wildcard $(CORE)/air/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_SFR=1 -DCONFIG_APRS=0 \
		-DCONFIG_P25=1 -DCONFIG_IMBE=0 -DCONFIG_AIR_RAW=1 -DHAL_VOCODER_LEND_BYTES=0x4000 -o $@ $(RCP25) -lm

# The same with P25 trunking (CONFIG_P25_TRUNK): a trunked site on the fake air, the follower in the radio core
TESTS   += radioCoreTestP25T
RCP25T  := $(RCP25) $(CORE)/p25/p25_tsbk.c $(CORE)/p25/p25_follow.c
radioCoreTestP25T: $(RCP25T) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) $(CORE)/dmr/dmrDataService.h \
                   $(CORE)/ui/ui_svc.h $(wildcard $(CORE)/p25/*.h) $(wildcard $(CORE)/air/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_SFR=1 -DCONFIG_APRS=0 \
		-DCONFIG_P25=1 -DCONFIG_P25_TRUNK=1 -DCONFIG_AIR_RAW=1 -DHAL_VOCODER_LEND_BYTES=0x4000 -o $@ $(RCP25T) -lm

# The same with P25 Phase 2 (CONFIG_P25_PHASE2): the site's TDMA grants are followed on a board whose air receives them.
# No vocoder lends memory
TESTS   += radioCoreTestP25T2
RCP25T2 := $(RCP25T) $(sort $(wildcard $(CORE)/p25/p25p2*.c))
radioCoreTestP25T2: $(RCP25T2) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) $(CORE)/dmr/dmrDataService.h \
                    $(CORE)/ui/ui_svc.h $(wildcard $(CORE)/p25/*.h) $(wildcard $(CORE)/air/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_SFR=1 -DCONFIG_APRS=0 \
		-DCONFIG_P25=1 -DCONFIG_P25_TRUNK=1 -DCONFIG_P25_PHASE2=1 -DCONFIG_AIR_RAW=1 -o $@ $(RCP25T2) -lm

# The same on a board whose vocoder lends P25 its memory: each decode overwrites the decoder's part of it, so the
# follower and the slot's receiver must sit above
TESTS   += radioCoreTestP25T2Lend
radioCoreTestP25T2Lend: $(RCP25T2) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) $(CORE)/dmr/dmrDataService.h \
                        $(CORE)/ui/ui_svc.h $(wildcard $(CORE)/p25/*.h) $(wildcard $(CORE)/air/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_SFR=1 -DCONFIG_APRS=0 \
		-DCONFIG_P25=1 -DCONFIG_P25_TRUNK=1 -DCONFIG_P25_PHASE2=1 -DCONFIG_AIR_RAW=1 \
		-DHAL_VOCODER_LEND_BYTES=0x4000 -DHAL_VOCODER_DECODE_BYTES=0x2400 -o $@ $(RCP25T2) -lm

# The same with NXDN conventional (CONFIG_NXDN): the far end is an NXDN engine on the fake board.air; the voice goes
# through the DMR side's vocoder path. No vocoder lends memory (as on the STM32 platform)
TESTS   += radioCoreTestNxdn radioCoreTestP25Nxdn
RCNXDN  := $(RCORE) $(CORE)/radio/radio_nxdn.c $(CORE)/radio/voice_play.c $(CORE)/radio/radio_air_mem.c $(CORE)/radio/radio_air_voice.c $(CORE)/nxdn/nxdn_engine.c $(CORE)/air/air_voice.c $(CORE)/nxdn/nxdn_scramble.c $(NXDN) $(CORE)/air/air_session.c \
           $(CORE)/air/air_framer.c $(FEC) $(CORE)/debuglink/debuglink_view_nxdn.c $(CORE)/hostlink/build_info.c
radioCoreTestNxdn: $(RCNXDN) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) $(CORE)/dmr/dmrDataService.h \
                   $(CORE)/ui/ui_svc.h $(wildcard $(CORE)/nxdn/*.h) $(wildcard $(CORE)/air/*.h) $(wildcard $(CORE)/dmr/ambe/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_SFR=1 -DCONFIG_APRS=0 \
		-DCONFIG_NXDN=1 -DCONFIG_NXDN_SCRAMBLER=1 -DCONFIG_AIR_RAW=1 -o $@ $(RCNXDN) -lm

# NXDN with a modem that plays the voice itself and takes frames from the MCU (play hooks): the call's frames go to it
TESTS   += radioCoreTestNxdnModemVoice
radioCoreTestNxdnModemVoice: $(RCNXDN) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) \
                             $(CORE)/dmr/dmrDataService.h $(CORE)/ui/ui_svc.h $(wildcard $(CORE)/nxdn/*.h) \
                             $(wildcard $(CORE)/air/*.h) $(wildcard $(CORE)/dmr/ambe/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_SFR=1 -DCONFIG_APRS=0 \
		-DCONFIG_NXDN=1 -DCONFIG_NXDN_SCRAMBLER=1 -DCONFIG_AIR_RAW=1 -DFAKE_MODEM_VOICE=1 -o $@ $(RCNXDN) -lm

# P25 and NXDN together, no lending vocoder: one engine at a time, NXDN in the memory P25 keeps for itself. With the
# detour (CONFIG_RADIO_DETOUR, docs/spec/debuglink.md 7.4), whose return covers the P25 and NXDN settings too
RCP25NX := $(RCNXDN) $(CORE)/radio/radio_p25.c $(CORE)/p25/p25_engine.c $(P25) $(CORE)/p25/p25Voice.c $(MBE) \
           $(CORE)/debuglink/debuglink_view_p25.c
radioCoreTestP25Nxdn: $(RCP25NX) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) $(CORE)/dmr/dmrDataService.h \
                      $(CORE)/ui/ui_svc.h $(wildcard $(CORE)/nxdn/*.h) $(wildcard $(CORE)/p25/*.h) $(wildcard $(CORE)/air/*.h) \
                      $(wildcard $(CORE)/dmr/ambe/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_SFR=1 -DCONFIG_APRS=0 \
		-DCONFIG_P25=1 -DCONFIG_NXDN=1 -DCONFIG_NXDN_SCRAMBLER=1 -DCONFIG_AIR_RAW=1 -DCONFIG_RADIO_DETOUR=1 -DCONFIG_MIC_TEST=1 -o $@ $(RCP25NX) -lm

# Every air mode together (P25, NXDN, YSF), no lending vocoder: dual watch between YSF and each other mode, DMR
# included, and the air modes with DMR
TESTS   += radioCoreTestAir
RCAIR   := $(RCP25NX) $(CORE)/radio/radio_ysf.c $(CORE)/ysf/ysf_engine.c $(YSF) $(CORE)/air/air_softmodem.c \
           $(CORE)/debuglink/debuglink_view_ysf.c
radioCoreTestAir: $(RCAIR) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) $(CORE)/dmr/dmrDataService.h \
                  $(CORE)/ui/ui_svc.h $(wildcard $(CORE)/nxdn/*.h) $(wildcard $(CORE)/p25/*.h) $(wildcard $(CORE)/ysf/*.h) \
                  $(wildcard $(CORE)/air/*.h) $(wildcard $(CORE)/dmr/ambe/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_SFR=1 -DCONFIG_APRS=0 \
		-DCONFIG_P25=1 -DCONFIG_NXDN=1 -DCONFIG_NXDN_SCRAMBLER=1 -DCONFIG_YSF=1 -DCONFIG_YSF_VW=1 -DCONFIG_YSF_POSITION=1 -DCONFIG_AIR_RAW=1 -o $@ $(RCAIR) -lm

# A refused start on the HR_C6000 provider itself (sim/hrc6000_air_sim.c): Fusion DN, P25 and NXDN from PTT to the
# driver's TX RAM and back
TESTS   += radioCoreTestHrcAir
RCHRC   := $(RCAIR) sim/hrc6000_air_sim.c $(ROOT)/drivers/modem/hrc_common/hrc6000_air.c $(ROOT)/drivers/modem/hrc6000/hrc6000.c \
           $(ROOT)/drivers/modem/hrc_common/hrc.c
radioCoreTestHrcAir: $(RCHRC) sim/hrc6000_air_sim.h $(ROOT)/drivers/modem/hrc_common/hrc6000_air.h $(wildcard $(CORE)/radio/*.h) \
                     $(wildcard $(CORE)/nxdn/*.h) $(wildcard $(CORE)/p25/*.h) $(wildcard $(CORE)/ysf/*.h) $(wildcard $(CORE)/air/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_SFR=1 -DCONFIG_APRS=0 -DRCT_HRC_AIR=1 \
		-DCONFIG_P25=1 -DCONFIG_NXDN=1 -DCONFIG_NXDN_SCRAMBLER=1 -DCONFIG_YSF=1 -DCONFIG_YSF_VW=1 -DCONFIG_YSF_POSITION=1 -DCONFIG_AIR_RAW=1 -o $@ $(RCHRC) -lm

# Every air mode with M17 (CONFIG_M17): its channels, the engine on the fake board.air, its voice on the PCM stream, and
# memory placement beside YSF VW without a lending vocoder
TESTS   += radioCoreTestM17
RCM17   := $(RCAIR) $(CORE)/radio/radio_m17.c $(CORE)/radio/radio_m17_mem.c $(CORE)/m17/m17_call.c \
           $(CORE)/m17/m17_engine.c $(CORE)/debuglink/debuglink_view_m17.c m17BenchStub.c \
           $(M17V) $(M17) out/c2/libc2fxp.a
# codec2-fixed-point as an archive, built with its own flags: the radio core tests' -Wshadow is for our code
C2OBJ   := $(patsubst %.c,out/c2/%.o,$(notdir $(C2SRC)))
out/c2/%.o: $(C2)/src/%.c
	@mkdir -p out/c2
	$(CC) $(CFLAGS) -O2 -I$(C2)/include -c $< -o $@
out/c2/libc2fxp.a: $(C2OBJ)
	ar rcs $@ $(C2OBJ)
radioCoreTestM17: $(RCM17) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) $(CORE)/dmr/dmrDataService.h \
                  $(CORE)/ui/ui_svc.h $(wildcard $(CORE)/m17/*.h) $(wildcard $(CORE)/ysf/*.h) $(wildcard $(CORE)/air/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -I$(C2)/include -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_SFR=1 -DCONFIG_APRS=0 \
		-DCONFIG_P25=1 -DCONFIG_NXDN=1 -DCONFIG_NXDN_SCRAMBLER=1 -DCONFIG_YSF=1 -DCONFIG_YSF_VW=1 -DCONFIG_M17=1 \
		-DCONFIG_AIR_RAW=1 -DCONFIG_SATELLITE_TLE=1 -o $@ $(RCM17) -lm

# D-STAR receive (docs/spec/dstar.md 9) on the air modes' build: the engine, the stream, the 2400 bit/s voice decoder
TESTS   += radioCoreTestDstar
RCDSTAR := $(RCAIR) $(CORE)/radio/radio_dstar.c $(CORE)/radio/radio_dstar_mem.c $(CORE)/dstar/dstar_engine.c \
           $(CORE)/dstar/dstar_tx.c \
           $(CORE)/dstar/dstar_frame.c $(CORE)/dstar/dstar_stream.c $(CORE)/debuglink/debuglink_view_dstar.c $(MBE2400)
radioCoreTestDstar: $(RCDSTAR) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) $(CORE)/dmr/dmrDataService.h \
                    $(CORE)/ui/ui_svc.h $(wildcard $(CORE)/dstar/*.h) $(wildcard $(CORE)/air/*.h) $(wildcard $(CORE)/mbe/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_SFR=1 -DCONFIG_APRS=0 \
		-DCONFIG_P25=1 -DCONFIG_NXDN=1 -DCONFIG_NXDN_SCRAMBLER=1 -DCONFIG_YSF=1 -DCONFIG_MBE2400=1 -DCONFIG_DSTAR=1 \
		-DCONFIG_AIR_RAW=1 -o $@ $(RCDSTAR) -lm

# The same with APRS and the position service: D-PRS positions taken and kept (dstar.md 8.2, 9.1)
TESTS   += radioCoreTestDstarAprs
RCDSTARA := $(RCDSTAR) $(CORE)/dstar/dstar_data.c $(CORE)/aprs/aprs.c $(CORE)/aprs/aprs_ax25.c $(CORE)/aprs/aprs_dmr.c \
            $(CORE)/aprs/aprs_host.c $(APRSLIB) $(CORE)/usbaudio/audio_mux.c $(CORE)/usbaudio/pcm_slip.c $(CORE)/ui/ui_svc_aprs.c
radioCoreTestDstarAprs: $(RCDSTARA) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) \
                        $(CORE)/dmr/dmrDataService.h $(CORE)/ui/ui_svc.h $(wildcard $(CORE)/dstar/*.h) $(wildcard $(CORE)/air/*.h) \
                        $(wildcard $(CORE)/mbe/*.h) $(wildcard $(CORE)/aprs/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_SFR=1 \
		-DCONFIG_P25=1 -DCONFIG_NXDN=1 -DCONFIG_NXDN_SCRAMBLER=1 -DCONFIG_YSF=1 -DCONFIG_MBE2400=1 -DCONFIG_DSTAR=1 \
		-DCONFIG_AIR_RAW=1 -o $@ $(RCDSTARA) -lm

# Every air mode on a board whose beeps can't sound on air (CAP_BEEP_NOT_ON_AIR): the talk permit before keying, in a
# hold, as DMR plays it. Only the air modes' tones run (RCT_AIR_HOLD_ONLY)
TESTS   += radioCoreTestAirHold
radioCoreTestAirHold: $(RCM17) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) $(CORE)/dmr/dmrDataService.h \
                  $(CORE)/ui/ui_svc.h $(wildcard $(CORE)/m17/*.h) $(wildcard $(CORE)/ysf/*.h) $(wildcard $(CORE)/air/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -I$(C2)/include -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_SFR=1 -DCONFIG_APRS=0 \
		-DCONFIG_P25=1 -DCONFIG_NXDN=1 -DCONFIG_NXDN_SCRAMBLER=1 -DCONFIG_YSF=1 -DCONFIG_YSF_VW=1 -DCONFIG_M17=1 \
		-DCONFIG_AIR_RAW=1 -DRCT_EXTRA_CAPS=CAP_BEEP_NOT_ON_AIR -DRCT_AIR_HOLD_ONLY=1 -o $@ $(RCM17) -lm

# The same with APRS: what the data service hears goes into the station list (a DMR APRS position, docs/spec/aprs.md 8.2)
TESTS   += radioCoreTestAprs
RCAPRS  := $(RCORE) $(CORE)/aprs/aprs.c $(CORE)/aprs/aprs_ax25.c $(CORE)/aprs/aprs_dmr.c $(CORE)/aprs/aprs_host.c $(APRSLIB) \
           $(CORE)/usbaudio/audio_mux.c $(CORE)/usbaudio/pcm_slip.c $(CORE)/ui/ui_svc_aprs.c
radioCoreTestAprs: $(RCAPRS) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) $(CORE)/dmr/dmrDataService.h \
                   $(CORE)/ui/ui_svc.h $(wildcard $(CORE)/aprs/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_SFR=1 -o $@ $(RCAPRS) -lm

# The same with APRS over DMR only (CONFIG_APRS_AFSK=0): the engine and the DMR backend, nothing of AX.25 compiled
TESTS   += radioCoreTestAprsDmr
RCAPRSD := $(RCORE) $(CORE)/aprs/aprs.c $(CORE)/aprs/aprs_dmr.c $(CORE)/aprs/aprs_host.c $(CORE)/aprs/aprs_fmt.c \
           $(CORE)/aprs/aprs_beacon.c
radioCoreTestAprsDmr: $(RCAPRSD) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) $(CORE)/dmr/dmrDataService.h \
                      $(CORE)/ui/ui_svc.h $(wildcard $(CORE)/aprs/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_SFR=1 -DCONFIG_APRS_AFSK=0 -o $@ $(RCAPRSD) -lm

# The everyday features (scan, beeps, battery, TOT warning, BCL, roger beep, 1750 Hz burst, VOX, battery saving)
TESTS   += radioFeaturesTest
RFTEST  := $(CORE)/audio/rx_agc.c radioFeaturesTest.c $(CORE)/radio/radio_sm.c $(CORE)/codeplug/codeplug_keys.c $(CORE)/radio/tones.c $(RFEAT) $(CORE)/dmr/call/dmr_call.c $(CORE)/dmr/fec/dmrCach.c \
           $(CORE)/dmr/call/dmr_lc.c $(CORE)/dmr/fec/dmrFec.c $(CORE)/dmr/fec/dmrSoftComb.c $(CORE)/dmr/ambe/ambeVoice.c $(CORE)/dmr/ambe/ambeFec.c \
           $(CORE)/dmr/dmrPrivacy.c $(CORE)/dmr/dmrAes.c $(CORE)/radio/radio_aes.c sim/dmr_sim_modem.c $(CORE)/dmr/dmrData.c $(CORE)/dmr/dmrDataService.c \
           $(CORE)/dmr/dmrLrrp.c $(CORE)/dmr/dmr_emergency.c $(CORE)/radio/morse.c $(CORE)/dmr/zoneShare.c $(CORE)/dmr/zoneShareSvc.c $(CORE)/dmr/dmrAirQueue.c \
           $(CORE)/settings/settings.c $(CORE)/storage/storage.c $(CORE)/usbaudio/audio_mux.c \
           $(CORE)/usbaudio/pcm_slip.c $(CORE)/dmr/sfrRunner.c $(CORE)/dmr/sfr.c $(POSLIB) \
           $(ROOT)/drivers/rf/subaudio/subaudio_rx.c $(ROOT)/drivers/rf/subaudio/subaudio.c

# CONFIG_NET_USRP without the gateway: only the radio core's half (host audio PTT, the shared stream) is tested here;
# the network half is usrpNetTest
radioFeaturesTest: $(RFTEST) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) $(wildcard $(CORE)/usbaudio/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_HOTSPOT=0 -DCONFIG_APRS=0 \
		-DCONFIG_NET_USRP=1 -o $@ $(RFTEST) -lm

# The same with voice prompts: their requests through the radio core (voice-prompts.md 10)
TESTS   += radioFeaturesTestVoice
RFVOICE := $(CORE)/voice/ima_adpcm.c $(CORE)/voice/voice_pack.c $(CORE)/voice/voice_play.c $(CORE)/voice/voice_say.c \
           $(CORE)/voice/voice_text.c $(CORE)/voice/voice_area.c
radioFeaturesTestVoice: $(RFTEST) $(RFVOICE) voice_test_pack.h $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/voice/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_HOTSPOT=0 -DCONFIG_APRS=0 \
		-DCONFIG_NET_USRP=1 -DCONFIG_VOICE_PROMPTS=1 -DRADIO_VOICE_AREA_TEST -o $@ $(RFTEST) $(RFVOICE) -lm

# The same with Mic input auto: the FM transmit reading (radio_sm fm_mic_auto)
TESTS   += radioFeaturesTestMicAuto
radioFeaturesTestMicAuto: $(RFTEST) $(CORE)/audio/mic_auto.c $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) $(wildcard $(CORE)/usbaudio/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_HOTSPOT=0 -DCONFIG_APRS=0 \
		-DCONFIG_NET_USRP=1 -DCONFIG_TX_MIC_LIMITER=1 -DCONFIG_MIC_AUTO=1 -o $@ $(RFTEST) $(CORE)/audio/mic_auto.c -lm

# The same without CONFIG_DUAL_WATCH: only the debug link's dual watch, two channels of one zone, ended by PTT
TESTS   += radioFeaturesTestNoDual
radioFeaturesTestNoDual: $(RFTEST) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h) $(wildcard $(CORE)/usbaudio/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_HOTSPOT=0 -DCONFIG_APRS=0 \
		-DCONFIG_NET_USRP=1 -DCONFIG_DUAL_WATCH=0 -o $@ $(RFTEST) -lm

# A volume potentiometer read on an ADC, as a position
TESTS   += volumePotTest

volumePotTest: volumePotTest.c $(CORE)/radio/volume_pot.c $(CORE)/radio/volume_pot.h $(CORE)/radio/cal_curve.h
	$(CC) $(CFLAGS) -o $@ volumePotTest.c $(CORE)/radio/volume_pot.c

# The volume knob power switch read from the battery sense line
TESTS   += powerSwitchTest

powerSwitchTest: powerSwitchTest.c $(CORE)/radio/power_switch.c $(CORE)/radio/power_switch.h
	$(CC) $(CFLAGS) -o $@ powerSwitchTest.c $(CORE)/radio/power_switch.c

TESTS   += powerKeyTest
powerKeyTest: powerKeyTest.c $(CORE)/radio/power_key.c $(CORE)/radio/power_key.h
	$(CC) $(CFLAGS) -o $@ powerKeyTest.c $(CORE)/radio/power_key.c

# DMR repeater roaming: the engine, and through the radio core against fake repeaters on the simulated modem
TESTS   += roamTest
ROAMT   := roamTest.c $(filter-out radioFeaturesTest.c,$(RFTEST)) $(CORE)/debuglink/debuglink_view_roam.c $(CORE)/debuglink/dl_fmt.c

roamTest: $(ROAMT) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_HOTSPOT=0 -DCONFIG_APRS=0 -o $@ \
		$(ROAMT) -lm

# APRS through the radio core, FM only (the engine, radio_sm.c's APRS block, a fake AFSK transmitter, the UI's APRS service)
TESTS   += aprsRadioTest
FMONLY  := -DCONFIG_DMR=0 -DCONFIG_DMR_PRIVACY=0 -DCONFIG_DMR_TALKER_ALIAS=0 -DCONFIG_DMR_SMS=0 -DCONFIG_DMR_ARS=0 \
           -DCONFIG_DMR_LRRP=0 -DCONFIG_DMR_SIGNALING=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_SFR=0 -DCONFIG_HOTSPOT=0
APRSRT  := aprsRadioTest.c $(CORE)/radio/radio_sm.c $(CORE)/codeplug/codeplug_keys.c $(CORE)/radio/tones.c $(CORE)/radio/tx_limit.c $(CORE)/radio/tone_search.c $(CORE)/radio/ref_trim.c $(CORE)/radio/scan.c $(CORE)/radio/beep.c $(CORE)/radio/spk_aux.c $(CORE)/radio/sigtone.c \
           $(CORE)/radio/vibe.c $(CORE)/codeplug/codeplug_talk.c $(CORE)/codeplug/zone_shift.c $(CORE)/codeplug/zone_settle.c \
           $(CORE)/radio/battery.c $(CORE)/radio/morse.c $(CORE)/settings/settings.c $(CORE)/storage/storage.c \
           $(CORE)/radio/radio_am.c $(CORE)/radio/radio_bcast.c $(CORE)/aprs/aprs.c $(CORE)/aprs/aprs_ax25.c $(CORE)/aprs/aprs_dmr.c $(CORE)/aprs/aprs_host.c $(APRSLIB) \
           $(CORE)/usbaudio/audio_mux.c $(CORE)/usbaudio/pcm_slip.c $(CORE)/ui/ui_svc_aprs.c \
           $(POSLIB) $(CORE)/ui/ui_svc_position.c

aprsRadioTest: $(APRSRT) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/aprs/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. $(FMONLY) -o $@ $(APRSRT) -lm

# The same with the MDC-1200 PTT ID (multi-mode derivative, core/mdc): its bursts go out through the same sender
TESTS   += aprsRadioMdcTest
aprsRadioMdcTest: $(APRSRT) $(CORE)/mdc/mdc1200.c $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/aprs/*.h) $(wildcard $(CORE)/mdc/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. $(FMONLY) -DCONFIG_MDC1200=1 -o $@ $(APRSRT) $(CORE)/mdc/mdc1200.c -lm

# Air band AM receive through the radio core (docs/spec/airband-and-broadcast.md 3), a fake board with CAP_AM_RX
TESTS   += radioListenBandsTest
AMTEST  := radioListenBandsTest.c $(filter-out radioFeaturesTest.c,$(RFTEST))

radioListenBandsTest: $(AMTEST) $(wildcard $(CORE)/radio/*.h) $(wildcard $(CORE)/dmr/call/*.h)
	$(CC) $(CFLAGS) $(CORE_HAL) -I. -DDMR_RX_TRACE=0 -DCONFIG_DMR_IP_GATEWAY=0 -DCONFIG_HOTSPOT=0 -DCONFIG_APRS=0 -o $@ $(AMTEST) -lm

inputTest: inputTest.c $(CORE)/input/input_engine.c $(CORE)/input/input_engine.h $(CORE)/input/input.h
	$(CC) $(CFLAGS) $(CORE_HAL) -o $@ inputTest.c $(CORE)/input/input_engine.c

# The input task's following of a channel switch (core/input/switch_follow.h)
switchFollowTest: switchFollowTest.c $(CORE)/input/switch_follow.h
	$(CC) $(CFLAGS) -I$(CORE) -Wshadow -o $@ switchFollowTest.c

# Side key assignment (core/input/keyassign.c) and its key map in the gesture engine
TESTS   += keyassignTest
# It reads every board's board.c key map: BOARD_IDS lists them, from boards/ (a new board is checked with no edit here)
KEYASSIGN_BOARDS := $(wildcard $(ROOT)/boards/*/board.c)
keyassignTest: $(CORE)/input/input_forward.c $(CORE)/input/input_forward.h keyassignTest.c $(CORE)/input/keyassign.c $(CORE)/input/keyassign.h $(CORE)/input/input_engine.c $(KEYASSIGN_BOARDS)
	$(CC) $(CFLAGS) $(CORE_HAL) '-DBOARD_IDS=$(foreach f,$(KEYASSIGN_BOARDS),"$(notdir $(patsubst %/,%,$(dir $(f))))",)' \
		-DCONFIG_SATELLITE_TLE=1 -o $@ keyassignTest.c $(CORE)/input/keyassign.c $(CORE)/input/input_engine.c \
		$(CORE)/input/input_forward.c
# The same without satellite tracking: Satellite is not offered and a stored one reads as Default
TESTS   += keyassignNoSatTest
keyassignNoSatTest: $(CORE)/input/input_forward.c $(CORE)/input/input_forward.h keyassignTest.c $(CORE)/input/keyassign.c $(CORE)/input/keyassign.h $(CORE)/input/input_engine.c $(KEYASSIGN_BOARDS)
	$(CC) $(CFLAGS) $(CORE_HAL) '-DBOARD_IDS=$(foreach f,$(KEYASSIGN_BOARDS),"$(notdir $(patsubst %/,%,$(dir $(f))))",)' \
		-DCONFIG_SATELLITE_TLE=0 -o $@ keyassignTest.c $(CORE)/input/keyassign.c $(CORE)/input/input_engine.c \
		$(CORE)/input/input_forward.c

# The key assignment slots against tests/vectors/key-assign.txt, which the Codeplug Editor's tests read too
TESTS   += keyassignVectorTest
keyassignVectorTest: keyassignVectorTest.c $(CORE)/input/keyassign.c $(CORE)/input/keyassign.h ../vectors/key-assign.txt
	$(CC) $(CFLAGS) $(CORE_HAL) -Wshadow -DCONFIG_DMR=1 -DCONFIG_YSF=1 -DCONFIG_SATELLITE_TLE=1 -DCONFIG_FM_TX_TONES=1 \
		-DCONFIG_VOICE_PROMPTS=1 -DCONFIG_LCD_CLOCK=1 -o $@ keyassignVectorTest.c $(CORE)/input/keyassign.c

TESTS   += keyassignLcdTest
keyassignLcdTest: keyassignLcdTest.c $(CORE)/input/keyassign.c $(CORE)/input/keyassign.h
	$(CC) $(CFLAGS) $(CORE_HAL) -DCONFIG_LCD_CLOCK=1 -o $@ keyassignLcdTest.c $(CORE)/input/keyassign.c

TESTS   += keyassignNoLcdTest
keyassignNoLcdTest: keyassignLcdTest.c $(CORE)/input/keyassign.c $(CORE)/input/keyassign.h
	$(CC) $(CFLAGS) $(CORE_HAL) -DCONFIG_LCD_CLOCK=1 -DNO_LCD -o $@ keyassignLcdTest.c $(CORE)/input/keyassign.c

# The rotary encoder's quadrature decoder (drivers/input/quadrature), shared by the boards
quadratureTest: quadratureTest.c $(ROOT)/drivers/input/quadrature/quadrature.c $(ROOT)/drivers/input/quadrature/quadrature.h
	$(CC) $(CFLAGS) -I$(ROOT)/drivers -Wshadow -o $@ quadratureTest.c $(ROOT)/drivers/input/quadrature/quadrature.c

# The hand mic key decoder on a UART shared with the PC link (drivers/input/serialmic)
serialmicTest: serialmicTest.c $(ROOT)/drivers/input/serialmic/serialmic.c $(ROOT)/drivers/input/serialmic/serialmic.h
	$(CC) $(CFLAGS) -I$(ROOT)/drivers -Wshadow -o $@ serialmicTest.c $(ROOT)/drivers/input/serialmic/serialmic.c

# A serial keypad hand mic's frames (drivers/input/anytone_mic, header only)
anytoneMicTest: anytoneMicTest.c $(ROOT)/drivers/input/anytone_mic/anytone_mic.h
	$(CC) $(CFLAGS) -I$(ROOT)/drivers -Wshadow -o $@ anytoneMicTest.c

btAtTest: btAtTest.c $(ROOT)/drivers/input/bt_at/bt_at.h $(ROOT)/drivers/input/bt_at/bt_at_session.h
	$(CC) $(CFLAGS) -I$(ROOT)/drivers -Wshadow -o $@ btAtTest.c

# The VOX mic level (drivers/audio/miclevel): the boards' analog-tap scale and the level from PCM blocks
# The second receiver's link (core/rx2): frames and both ends back to back
TESTS   += rx2LinkTest
rx2LinkTest: rx2LinkTest.c $(CORE)/rx2/rx2_link.c $(CORE)/rx2/rx2_link.h $(ROOT)/hal/hal_rx2.h
	$(CC) $(CFLAGS) $(CORE_HAL) -o $@ rx2LinkTest.c $(CORE)/rx2/rx2_link.c
# The second receiver's SoC as the main SoC's second DMR transmitter (core/rx2/rx2_dmr.c) over the link
TESTS   += rx2DmrTest
rx2DmrTest: rx2DmrTest.c $(CORE)/rx2/rx2_dmr.c $(CORE)/rx2/rx2_dmr.h $(CORE)/rx2/rx2_link.c $(CORE)/rx2/rx2_link.h \
            $(ROOT)/hal/hal_dmr_modem.h
	$(CC) $(CFLAGS) $(CORE_HAL) -o $@ rx2DmrTest.c $(CORE)/rx2/rx2_dmr.c $(CORE)/rx2/rx2_link.c
# The debug link's peek and poke (core/debuglink/dl_mem.c): widths, the arming key, pins
TESTS   += dlMemTest
dlMemTest: dlMemTest.c $(CORE)/debuglink/dl_mem.c $(CORE)/debuglink/dl_mem.h $(CORE)/debuglink/debuglink_proto.h
	$(CC) $(CFLAGS) $(CORE_HAL) -o $@ dlMemTest.c $(CORE)/debuglink/dl_mem.c
TESTS   += miclevelTest
miclevelTest: miclevelTest.c $(ROOT)/drivers/audio/miclevel/miclevel.h
	$(CC) $(CFLAGS) -Wshadow -o $@ miclevelTest.c -lm
# ADC audio as PCM for the APRS demodulator (drivers/audio/adc_pcm): the ring, the bias, a packet through the demodulator
TESTS   += adcPcmTest
ADCPCM  := adcPcmTest.c $(CORE)/aprs/ax25.c $(CORE)/aprs/hdlc.c $(CORE)/aprs/afsk.c
adcPcmTest: $(ADCPCM) $(ROOT)/drivers/audio/adc_pcm/adc_pcm.h $(CORE)/aprs/afsk.h
	$(CC) $(CFLAGS) -Wshadow -o $@ $(ADCPCM) -lm
# The sample tap's codes (drivers/audio/sample_tap): the same levels as the boards' own formulas before it was shared
# The receive tap's lending and the transmit line's air side and PA timing (drivers/audio/sample_tap/tap_lend.c,
# drivers/audio/line_tap)
TESTS   += lineTapTest
lineTapTest: lineTapTest.c $(ROOT)/drivers/audio/sample_tap/tap_lend.c $(ROOT)/drivers/audio/sample_tap/tap_lend.h \
	     $(ROOT)/drivers/audio/line_tap/line_tap.c $(ROOT)/drivers/audio/line_tap/line_tap.h stubs/mcu_io/mcu_io.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Istubs/mcu_io -DCONFIG_AIR=1 -DCONFIG_APRS=1 -DCONFIG_DTMF=1 -DCONFIG_FM_TX_TONES=1 \
	      -Wshadow -o $@ lineTapTest.c
TESTS   += sampleTapTest
sampleTapTest: sampleTapTest.c $(ROOT)/drivers/audio/sample_tap/sample_tap.h $(ROOT)/drivers/audio/tone_synth/tone_synth.h $(ROOT)/drivers/audio/adc_pcm/adc_pcm.h
	$(CC) $(CFLAGS) -Wshadow -o $@ sampleTapTest.c
# The ring-to-block rate converter for ADC audio on the PCM stream (drivers/audio/resample)
TESTS   += resampleTest
resampleTest: resampleTest.c $(ROOT)/drivers/audio/resample/resample.h
	$(CC) $(CFLAGS) -Wshadow -o $@ resampleTest.c -lm
# The battery average and charge estimate the radios share (drivers/power/battery)
TESTS   += batteryTest
batteryTest: batteryTest.c $(ROOT)/drivers/power/battery/battery.h
	$(CC) $(CFLAGS) -I$(ROOT)/drivers -Wshadow -o $@ batteryTest.c
# The backlight ramp the UI task runs on radios that give hal_display_t backlight_ramp_ms (core/ui/backlight_ramp)
TESTS   += backlightRampTest
backlightRampTest: backlightRampTest.c $(CORE)/ui/backlight_ramp.c $(CORE)/ui/backlight_ramp.h
	$(CC) $(CFLAGS) -I$(CORE) -Wshadow -o $@ backlightRampTest.c $(CORE)/ui/backlight_ramp.c
# The band check of hal/board.h, which the core and the radios share
TESTS   += boardBandTest
boardBandTest: boardBandTest.c $(ROOT)/hal/board.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ boardBandTest.c

run: run-core
run-core: radioCoreTest radioCorePaLevelTest radioCoreTestNoVfoDmr radioCoreTestModemVoice radioCoreTestNoAm radioCoreTestP25 radioCoreTestP25NoCodec radioCoreTestP25NoAgc radioCoreTestP25T radioCoreTestP25T2 radioCoreTestP25T2Lend radioCoreTestNxdn radioCoreTestNxdnModemVoice radioCoreTestP25Nxdn radioCoreTestAir radioCoreTestHrcAir radioCoreTestM17 radioCoreTestDstar radioCoreTestDstarAprs radioCoreTestAirHold radioCoreTestAprs radioCoreTestAprsDmr radioFeaturesTest radioFeaturesTestMicAuto radioFeaturesTestNoDual radioFeaturesTestVoice roamTest radioListenBandsTest inputTest switchFollowTest aprsRadioTest aprsRadioMdcTest quadratureTest serialmicTest anytoneMicTest btAtTest miclevelTest resampleTest \
          adcPcmTest sampleTapTest lineTapTest rx2LinkTest rx2DmrTest dlMemTest keyassignTest keyassignNoSatTest keyassignVectorTest keyassignLcdTest keyassignNoLcdTest uiFlowTestLcd volumePotTest powerSwitchTest powerKeyTest boardBandTest batteryTest afskTonegenTest backlightRampTest
	./aprsRadioTest
	./aprsRadioMdcTest
	./afskTonegenTest
	./radioCoreTest
	./radioCorePaLevelTest
	./radioCoreTestNoVfoDmr
	./radioCoreTestModemVoice
	./radioCoreTestNoAm
	./radioCoreTestP25
	./radioCoreTestP25NoAgc
	./radioCoreTestP25NoCodec
	./radioCoreTestNxdn
	./radioCoreTestNxdnModemVoice
	./radioCoreTestP25Nxdn
	./radioCoreTestAir
	./radioCoreTestHrcAir
	./radioCoreTestM17
	./radioCoreTestDstar
	./radioCoreTestDstarAprs
	./radioCoreTestAirHold
	./radioCoreTestP25T
	./radioCoreTestP25T2
	./radioCoreTestP25T2Lend
	./radioCoreTestAprs
	./radioCoreTestAprsDmr
	./radioFeaturesTest
	./radioFeaturesTestMicAuto
	./radioFeaturesTestNoDual
	./radioFeaturesTestVoice
	./roamTest
	./radioListenBandsTest
	./inputTest
	./switchFollowTest
	./quadratureTest
	./serialmicTest
	./anytoneMicTest
	./btAtTest
	./miclevelTest
	./adcPcmTest
	./sampleTapTest
	./lineTapTest
	./resampleTest
	./rx2LinkTest
	./rx2DmrTest
	./dlMemTest
	./keyassignTest
	./keyassignNoSatTest
	./keyassignVectorTest
	./keyassignLcdTest
	./keyassignNoLcdTest
	./uiFlowTestLcd
	./volumePotTest
	./powerSwitchTest
	./powerKeyTest
	./boardBandTest
	./batteryTest
	./backlightRampTest
.PHONY: run-core

# The read-only codeplug (open-firmware layout and built-in channels), on fake flash images
FLASH_HAL := -I$(ROOT)/hal -Wshadow
TESTS   += codeplugTest codeplugTestNoMdc

codeplugTest: codeplugTest.c $(CORE)/codeplug/codeplug.c $(CORE)/codeplug/codeplug_kv.c $(CORE)/codeplug/codeplug_tag.c $(CORE)/codeplug/codeplug.h $(CORE)/codeplug/dmr_iddb.c $(CORE)/codeplug/dmr_iddb.h $(CORE)/storage/storage.c
	$(CC) $(CFLAGS) $(FLASH_HAL) -DCONFIG_MDC1200=1 -o $@ codeplugTest.c $(CORE)/codeplug/codeplug.c $(CORE)/codeplug/codeplug_kv.c $(CORE)/codeplug/codeplug_tag.c $(CORE)/codeplug/dmr_iddb.c $(CORE)/storage/storage.c -lm

# The same without MDC-1200: an FM channel's signaling ID bytes stay as they are (codeplug.c)
codeplugTestNoMdc: codeplugTest.c $(CORE)/codeplug/codeplug.c $(CORE)/codeplug/codeplug_kv.c $(CORE)/codeplug/codeplug_tag.c $(CORE)/codeplug/codeplug.h $(CORE)/codeplug/dmr_iddb.c $(CORE)/codeplug/dmr_iddb.h $(CORE)/storage/storage.c
	$(CC) $(CFLAGS) $(FLASH_HAL) -DCONFIG_MDC1200=0 -o $@ codeplugTest.c $(CORE)/codeplug/codeplug.c $(CORE)/codeplug/codeplug_kv.c $(CORE)/codeplug/codeplug_tag.c $(CORE)/codeplug/dmr_iddb.c $(CORE)/storage/storage.c -lm

# The text editor's Back: one character per press, a Chinese name by its three UTF-8 bytes (core/ui/text_edit.h)
TESTS += textEditTest
textEditTest: textEditTest.c $(CORE)/ui/text_edit.h
	$(CC) $(CFLAGS) -o $@ textEditTest.c

run: run-text
run-text: textEditTest
	./textEditTest
.PHONY: run-text

# The same without format C (CONFIG_IDDB_COMPACT=0): a format C database is no database (iddb-compact.md 3.1)
TESTS   += codeplugNoCompactTest

codeplugNoCompactTest: codeplugTest.c $(CORE)/codeplug/codeplug.c $(CORE)/codeplug/codeplug_kv.c $(CORE)/codeplug/codeplug_tag.c $(CORE)/codeplug/codeplug.h $(CORE)/codeplug/dmr_iddb.c $(CORE)/codeplug/dmr_iddb.h $(CORE)/storage/storage.c
	$(CC) $(CFLAGS) $(FLASH_HAL) -DCONFIG_IDDB_COMPACT=0 -o $@ codeplugTest.c $(CORE)/codeplug/codeplug.c $(CORE)/codeplug/codeplug_kv.c $(CORE)/codeplug/codeplug_tag.c $(CORE)/codeplug/dmr_iddb.c $(CORE)/storage/storage.c -lm

# The power byte on 2-, 3-, 6-, 7-, 8- and 9-level radios, and on a board with its own bytes (power_bytes)
TESTS   += codeplugPower2Test codeplugPower3Test codeplugPower6Test codeplugPower7Test codeplugPower8Test codeplugPower9Test codeplugPowerBytesTest

codeplugPower%Test: codeplugPowerTest.c $(CORE)/codeplug/codeplug.c $(CORE)/codeplug/codeplug_kv.c $(CORE)/codeplug/codeplug_tag.c $(CORE)/codeplug/codeplug.h $(CORE)/codeplug/dmr_iddb.c $(CORE)/storage/storage.c
	$(CC) $(CFLAGS) $(FLASH_HAL) -DPOWER_COUNT=$* -o $@ codeplugPowerTest.c $(CORE)/codeplug/codeplug.c $(CORE)/codeplug/codeplug_kv.c $(CORE)/codeplug/codeplug_tag.c $(CORE)/codeplug/dmr_iddb.c $(CORE)/storage/storage.c
codeplugPowerBytesTest: codeplugPowerTest.c $(CORE)/codeplug/codeplug.c $(CORE)/codeplug/codeplug_kv.c $(CORE)/codeplug/codeplug_tag.c $(CORE)/codeplug/codeplug.h $(CORE)/codeplug/dmr_iddb.c $(CORE)/storage/storage.c
	$(CC) $(CFLAGS) $(FLASH_HAL) -DPOWER_COUNT=5 -DPOWER_BYTES -o $@ codeplugPowerTest.c $(CORE)/codeplug/codeplug.c $(CORE)/codeplug/codeplug_kv.c $(CORE)/codeplug/codeplug_tag.c $(CORE)/codeplug/dmr_iddb.c $(CORE)/storage/storage.c

# The calibration curve every board's reader shares
TESTS   += calCurveTest sqlRssiTest

calCurveTest: calCurveTest.c $(CORE)/radio/cal_curve.h
	$(CC) $(CFLAGS) -Wshadow -o $@ calCurveTest.c
sqlRssiTest: sqlRssiTest.c $(CORE)/radio/sql_rssi.c $(CORE)/radio/sql_rssi.h $(CORE)/radio/radio_sm.h
	$(CC) $(CFLAGS) -Wshadow -I$(ROOT)/hal -o $@ sqlRssiTest.c $(CORE)/radio/sql_rssi.c

run: run-flash
run-flash: codeplugTest codeplugTestNoMdc codeplugNoCompactTest calCurveTest sqlRssiTest codeplugPower2Test codeplugPower3Test codeplugPower6Test codeplugPower7Test codeplugPower8Test codeplugPower9Test codeplugPowerBytesTest
	./codeplugPower2Test
	./codeplugPower3Test
	./codeplugPower6Test
	./codeplugPower7Test
	./codeplugPower8Test
	./codeplugPower9Test
	./codeplugPowerBytesTest
	./codeplugTest
	./codeplugTestNoMdc
	./codeplugNoCompactTest
	./calCurveTest
	./sqlRssiTest
.PHONY: run-flash

# The AT1846S driver: frequency word, register cache and write sequences, on a fake bus
TESTS   += at1846sTest subaudioTest

SUBAUDIO := $(ROOT)/drivers/rf/subaudio/subaudio.c
# The RF chips' register bus (drivers/rf/rfbus): every RF chip driver test links it
RFBUS    := $(ROOT)/drivers/rf/rfbus/rfbus.c

at1846sTest: at1846sTest.c $(ROOT)/drivers/rf/at1846s/at1846s.c $(ROOT)/drivers/rf/at1846s/at1846s.h $(SUBAUDIO)
	$(CC) $(CFLAGS) -Wshadow -o $@ at1846sTest.c $(ROOT)/drivers/rf/at1846s/at1846s.c $(SUBAUDIO)

# The sub-audio math the RF drivers share: the DCS Golay word
subaudioTest: subaudioTest.c $(SUBAUDIO) $(ROOT)/drivers/rf/subaudio/subaudio.h
	$(CC) $(CFLAGS) -Wshadow -o $@ subaudioTest.c $(SUBAUDIO)

# The QA4818-class transceiver: pure helpers and register sequences on a fake bus
TESTS   += qa4818Test

qa4818Test: qa4818Test.c $(ROOT)/drivers/rf/qa4818/qa4818.c $(ROOT)/drivers/rf/qa4818/qa4818.h \
            $(ROOT)/drivers/rf/superhet/superhet.h $(RFBUS) $(SUBAUDIO)
	$(CC) $(CFLAGS) -Wshadow -o $@ qa4818Test.c $(ROOT)/drivers/rf/qa4818/qa4818.c $(RFBUS) $(SUBAUDIO)

# The WX4818N-class transceiver: the bus's two address formats, the probe beside the QA4818N's, pure helpers and
# register sequences on a fake bus
TESTS   += wx4818nTest

wx4818nTest: wx4818nTest.c $(ROOT)/drivers/rf/wx4818n/wx4818n.c $(ROOT)/drivers/rf/wx4818n/wx4818n.h \
             $(ROOT)/drivers/rf/superhet/superhet.h \
             $(ROOT)/drivers/rf/qa4818/qa4818.c $(RFBUS) $(ROOT)/drivers/rf/rfbus/rfbus.h $(SUBAUDIO)
	$(CC) $(CFLAGS) -Wshadow -o $@ wx4818nTest.c $(ROOT)/drivers/rf/wx4818n/wx4818n.c $(ROOT)/drivers/rf/qa4818/qa4818.c \
		$(RFBUS) $(SUBAUDIO)

run: run-rf
run-rf: at1846sTest subaudioTest qa4818Test wx4818nTest
	./at1846sTest
	./subaudioTest
	./qa4818Test
	./wx4818nTest
.PHONY: run-rf

# The SKY72310 synthesizer's divider words against the data sheet and a register model, the HR_C5000 variant of the
# HR_C6000 driver, and the GPS NMEA line framing and receive ring the GPS drivers share
TESTS   += sky72310Test hrc5000Test nmeaLineTest gpsRxTest

sky72310Test: sky72310Test.c $(ROOT)/drivers/rf/sky72310/sky72310.c $(ROOT)/drivers/rf/sky72310/sky72310.h
	$(CC) $(CFLAGS) -Wshadow -o $@ sky72310Test.c $(ROOT)/drivers/rf/sky72310/sky72310.c

# The HR_C5000 driver with the shared code only: the HR_C6000 driver is not linked
HRC5K := $(ROOT)/drivers/modem/hrc5000/hrc5000.c $(ROOT)/drivers/modem/hrc_common/hrc.c $(ROOT)/drivers/modem/hrc_common/hrc6000_dmr.c \
         $(ROOT)/core/dmr/ambe/ambeFec.c $(ROOT)/core/dmr/fec/dmrFec.c $(ROOT)/core/dmr/fec/dmrSoftComb.c
hrc5000Test: hrc5000Test.c $(HRC5K) $(wildcard $(ROOT)/drivers/modem/hrc5000/*.h $(ROOT)/drivers/modem/hrc_common/*.h) $(ROOT)/hal/hal_dmr_modem.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ hrc5000Test.c $(HRC5K)

# The SCT baseband driver (drivers/modem/sct): packets, both chips' boot and voice set-up, the DMR engine on a fake chip
TESTS   += sctTest
SCT := $(ROOT)/drivers/modem/sct/sct_pkt.c $(ROOT)/drivers/modem/sct/sct_host.c $(ROOT)/drivers/modem/sct/sct_dmr.c \
	$(ROOT)/drivers/modem/sct/sct_health.c $(ROOT)/drivers/modem/sct/sct_ident.c
sctTest: sctTest.c $(SCT) $(wildcard $(ROOT)/drivers/modem/sct/*.h) $(ROOT)/hal/hal_dmr_modem.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ sctTest.c $(SCT)

nmeaLineTest: nmeaLineTest.c $(ROOT)/drivers/gps/nmea_line/nmea_line.c $(ROOT)/drivers/gps/nmea_line/nmea_line.h
	$(CC) $(CFLAGS) -Wshadow -o $@ nmeaLineTest.c $(ROOT)/drivers/gps/nmea_line/nmea_line.c

gpsRxTest: gpsRxTest.c $(ROOT)/drivers/gps/gps_rx/gps_rx.c $(ROOT)/drivers/gps/gps_rx/gps_rx.h \
           $(ROOT)/drivers/gps/nmea_line/nmea_line.c $(ROOT)/drivers/gps/nmea_line/nmea_line.h
	$(CC) $(CFLAGS) -Wshadow -o $@ gpsRxTest.c $(ROOT)/drivers/gps/gps_rx/gps_rx.c \
		$(ROOT)/drivers/gps/nmea_line/nmea_line.c

# The GPS rate hunt (drivers/gps/gps_rx/gps_baud.c) with canned NMEA
TESTS   += gpsBaudTest
gpsBaudTest: gpsBaudTest.c $(ROOT)/drivers/gps/gps_rx/gps_baud.c $(ROOT)/drivers/gps/gps_rx/gps_baud.h \
             $(ROOT)/drivers/gps/gps_rx/gps_rx.c $(ROOT)/drivers/gps/gps_rx/gps_rx.h $(ROOT)/drivers/gps/nmea_line/nmea_line.c
	$(CC) $(CFLAGS) -Wshadow -o $@ gpsBaudTest.c $(ROOT)/drivers/gps/gps_rx/gps_baud.c \
		$(ROOT)/drivers/gps/gps_rx/gps_rx.c $(ROOT)/drivers/gps/nmea_line/nmea_line.c

# A GPS module's set-up sentences (drivers/gps/gps_rx/gps_setup.c): the module by its sentence, the framing
TESTS   += gpsSetupTest
gpsSetupTest: gpsSetupTest.c $(ROOT)/drivers/gps/gps_rx/gps_setup.c $(ROOT)/drivers/gps/gps_rx/gps_setup.h \
              $(ROOT)/drivers/gps/nmea_line/nmea_line.c
	$(CC) $(CFLAGS) -Wshadow -o $@ gpsSetupTest.c $(ROOT)/drivers/gps/gps_rx/gps_setup.c \
		$(ROOT)/drivers/gps/nmea_line/nmea_line.c

# When a GPS module is powered: the start-up probe, then Settings > Location > GPS (drivers/gps/gps_rx/gps_power.c)
TESTS   += gpsPowerTest
gpsPowerTest: gpsPowerTest.c $(ROOT)/drivers/gps/gps_rx/gps_power.c $(ROOT)/drivers/gps/gps_rx/gps_power.h
	$(CC) $(CFLAGS) -Wshadow -o $@ gpsPowerTest.c $(ROOT)/drivers/gps/gps_rx/gps_power.c

# The STM32 codec descriptor (platform/stm32f4/codec_desc.h): its checks, and codec sectors 10 and 11 as
# tools/codec_extract.py merges them (docs/spec/codec-placement.md)
TESTS   += codecDescTest

codecDescTest: codecDescTest.c $(ROOT)/platform/stm32f4/codec_desc.h
	$(CC) $(CFLAGS) -Wshadow -o $@ codecDescTest.c

# The two-level analog keypad (drivers/input/adckeys) a hand microphone may use
TESTS   += adckeysTest

adckeysTest: adckeysTest.c $(ROOT)/drivers/input/adckeys/adckeys.c $(ROOT)/drivers/input/adckeys/adckeys.h
	$(CC) $(CFLAGS) -Wshadow -o $@ adckeysTest.c $(ROOT)/drivers/input/adckeys/adckeys.c

run: run-chips
run-chips: sky72310Test hrc5000Test sctTest nmeaLineTest gpsRxTest gpsBaudTest gpsSetupTest gpsPowerTest adckeysTest codecDescTest
	./sky72310Test
	./hrc5000Test
	./sctTest
	./nmeaLineTest
	./gpsRxTest
	./gpsBaudTest
	./gpsSetupTest
	./gpsPowerTest
	./adckeysTest
	python3 -I $(ROOT)/tools/codec_extract.py --test-desc codec_desc_test.bin --board dm1701
	python3 -I $(ROOT)/tools/codec_extract.py --test-desc codec_desc_md380.bin --board md380
	python3 -I $(ROOT)/tools/codec_extract.py --test-desc codec_desc_md9600.bin --board dm1701 \
		--test-profile de368437de05307d3e217f049bb5e30b1a8ec201e50b8e81aa5c506089c53532
	python3 -I $(ROOT)/tools/codec_extract.py --test-desc codec_desc_md9600own.bin --board md9600
	./codecDescTest codec_desc_test.bin codec_desc_md380.bin codec_desc_md9600.bin codec_desc_md9600own.bin
.PHONY: run-chips

# Sub-audio: the DCS Golay word, and the software CTCSS / DCS detector and tone generators for radios without a sub-audio chip
# (docs/spec/hardware-md380.md 6.4), on synthetic signals
TESTS   += subaudioDspTest
SUBAUDIO_ALL := $(wildcard $(ROOT)/drivers/rf/subaudio/*.c)

subaudioDspTest: subaudioDspTest.c $(SUBAUDIO_ALL) $(wildcard $(ROOT)/drivers/rf/subaudio/*.h) $(CORE)/radio/tones.c
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ subaudioDspTest.c $(SUBAUDIO_ALL) $(CORE)/radio/tones.c -lm

run: run-subaudio
run-subaudio: subaudioTest subaudioDspTest
	./subaudioTest
	./subaudioDspTest
.PHONY: run-subaudio

# The language tables and the text keys (tr_keys.h), as the firmware build makes them (tools/i18n.py)
LANG_H := out/gen/lang_tables.h
ifneq ($(filter i18n-failed,$(shell python3 $(ROOT)/tools/i18n.py --gen $(LANG_H) || echo i18n-failed)),)
$(error tools/i18n.py --gen failed (above))
endif
# UI drawing: text helpers, changed-row flushing, Home and quick settings at each display class (out/*.ppm to look at)
UI      := $(CORE)/audio/rx_agc.c $(CORE)/audio/mic_auto.c $(CORE)/ui/gfx.c $(CORE)/ui/fonts.c $(CORE)/ui/fmt.c $(CORE)/ui/i18n.c $(CORE)/ui/ui_screens.c $(CORE)/ui/ui_grid.c $(CORE)/ui/ui_svc_stub.c \
           $(CORE)/dmr/trunk/t3_sys.c
TESTS   += gfxTest

gfxTest: gfxTest.c $(UI) $(LANG_H) $(wildcard $(CORE)/ui/*.h $(CORE)/ui/fonts/*.inc)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Iout/gen -Wshadow -DGFX_INDEXED=1 -DGFX_MAX_ROWS=240u -DCONFIG_NET_WEBCTL=1 -o $@ gfxTest.c $(UI)

# The same with a CJK catalog (CONFIG_LANG_ZH): text is UTF-8, a character of it is a 16 px glyph of the CJK face, widths
# add up in pixels, and a cut keeps whole characters (core/ui/cjk_font.h, docs/spec/ui.md 2.5)
CJK     := $(CORE)/ui/cjk_font.c $(CORE)/ui/cjk_font_data.c
TESTS   += gfxTestZh
gfxTestZh: gfxTest.c $(UI) $(CJK) $(LANG_H) $(wildcard $(CORE)/ui/*.h $(CORE)/ui/fonts/*.inc)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Iout/gen -Wshadow -DGFX_INDEXED=1 -DGFX_MAX_ROWS=240u -DCONFIG_NET_WEBCTL=1 -DCONFIG_LANG_ZH=1 -o $@ gfxTest.c $(UI) $(CJK)

# The frame buffer's last bytes with a GFX_FB_BYTES that is not a multiple of 4 (the DM-32UV's, sized from its insets):
# a safe area of exactly that size, drawn to its bottom right corner. Always under AddressSanitizer, which is what sees
# a write past the buffer: without it the bytes land in the next variable and nothing fails
TESTS   += gfxFbEdgeTest
gfxFbEdgeTest: gfxFbEdgeTest.c $(CORE)/ui/gfx.c $(CORE)/ui/fonts.c $(wildcard $(CORE)/ui/*.h $(CORE)/ui/fonts/*.inc)
	$(CC) $(CFLAGS) -fsanitize=address -fno-omit-frame-pointer -I$(ROOT)/hal -Wshadow -DGFX_INDEXED=1 -DGFX_FB_BYTES=34410u \
	      -DGFX_MAX_ROWS=320u -o $@ gfxFbEdgeTest.c $(CORE)/ui/gfx.c $(CORE)/ui/fonts.c

# The language lookup and the fonts' Latin-1 glyphs, with Spanish, without, without but with the letters, and with Spanish
# the default (core/ui/i18n.c, docs/spec/ui.md 2.5)
TESTS   += i18nTest i18nTestNoLang i18nTestLetters i18nTestDefault
I18N    := $(CORE)/ui/i18n.c $(CORE)/ui/fonts.c
i18nTest: i18nTest.c $(I18N) $(LANG_H) $(wildcard $(CORE)/ui/*.h $(CORE)/ui/fonts/*.inc)
	$(CC) $(CFLAGS) -Iout/gen -Wshadow -DCONFIG_FONT_XL=1 -DFONT_BOTH -o $@ i18nTest.c $(I18N)
i18nTestNoLang: i18nTest.c $(I18N) $(LANG_H) $(wildcard $(CORE)/ui/*.h $(CORE)/ui/fonts/*.inc)
	$(CC) $(CFLAGS) -Iout/gen -Wshadow -DCONFIG_FONT_XL=1 -DFONT_BOTH -DCONFIG_LANG_ES=0 -o $@ i18nTest.c $(I18N)
i18nTestLetters: i18nTest.c $(I18N) $(LANG_H) $(wildcard $(CORE)/ui/*.h $(CORE)/ui/fonts/*.inc)
	$(CC) $(CFLAGS) -Iout/gen -Wshadow -DCONFIG_FONT_XL=1 -DFONT_BOTH -DCONFIG_LANG_ES=0 -DCONFIG_FONT_LATIN1=1 -o $@ \
		i18nTest.c $(I18N)
i18nTestDefault: i18nTest.c $(I18N) $(LANG_H) $(wildcard $(CORE)/ui/*.h $(CORE)/ui/fonts/*.inc)
	$(CC) $(CFLAGS) -Iout/gen -Wshadow -DCONFIG_FONT_XL=1 -DFONT_BOTH -DCONFIG_LANG_DEFAULT_ES=1 -o $@ i18nTest.c $(I18N)

# The UI host simulator (tests/host/sim/ui_sim.c): the whole of core/ui against a simulated radio, codeplug and
# board at any display geometry and key map. uiFlowTest runs the task flows of docs/ux/task-flows.md against their
# press budgets, crawls every screen (BACK leaves it, long BACK reaches Home, the status strip is drawn) and checks
# the long-press rules; uiSim renders screens to PNG (make ui-gallery: docs/ux/screens/, contact sheets in
# docs/ux/screens/sheets/). Built without the __attribute__ override above so the weak service stubs
# (ui_svc_stub.c) give way to the simulator's.
UIAPP   := $(UI) $(CORE)/ui/ui_app.c $(CORE)/ui/ui_menus.c $(CORE)/ui/ui_rooms.c $(CORE)/ui/ui_find.c $(CORE)/ui/ui_aprs.c $(CORE)/ui/ui_position.c $(CORE)/ui/ui_gps.c $(CORE)/ui/ui_rssi.c $(CORE)/ui/ui_satellite.c $(CORE)/ui/ui_clock.c $(CORE)/clock/utc.c $(CORE)/position/maidenhead.c $(CORE)/position/utm.c $(CORE)/ui/ui_dual.c $(CORE)/radio/tones.c \
           $(CORE)/codeplug/codeplug_talk.c $(CORE)/codeplug/zone_edit.c $(CORE)/codeplug/zone_shift.c $(CORE)/radio/radio_am.c \
           $(CORE)/radio/radio_bcast.c $(CORE)/support/sha256.c $(CORE)/support/image_hash.c \
           $(CORE)/support/support_info.c $(CORE)/input/keyassign.c $(CORE)/voice/voice_text.c $(CORE)/m17/m17_addr.c \
           sim/ui_sim.c sim/ui_png.c
# The About page's data header, as the firmware build makes it (tools/gen_about.py; the STM32F4 list stands in)
ABOUT_H := out/gen/rfoundry_about.h
$(shell python3 $(ROOT)/tools/gen_about.py $(firstword $(wildcard $(ROOT)/MAINTAINERS) $(ROOT)/AUTHORS) $(ROOT)/platform/stm32f4/THIRD_PARTY $(ABOUT_H) >/dev/null)
UIFLAGS := -std=gnu99 -Wall -Wextra -Wno-unused-parameter -Wshadow -g $(COVFLAGS) $(SANFLAGS) -I$(CORE) -I$(ROOT)/hal -I. -Iout/gen \
           '-DGFX_FB_BYTES=(320u*320u*2u)' -DGFX_MAX_ROWS=320 -DCONFIG_FONT_XL=1 -DFONT_BOTH -DGFX_INDEXED=1 -DGFX_FIT_TRACE -DCONFIG_MIC_TEST=1
UIDEPS  := $(UIAPP) $(ABOUT_H) $(LANG_H) $(CORE)/dsp/speech_meter.h $(wildcard $(CORE)/ui/*.h $(CORE)/ui/fonts/*.inc sim/ui_sim.h sim/menu_keys.h)
TESTS   += uiFlowTest uiFlowTestNoColor uiSim
TESTS   += uiFlowTestSatellite uiFlowTestTsq uiFlowTestNoPowerMenu uiFlowTestNoSignalMeter

uiFlowTestNoSignalMeter: uiFlowTest.c $(UIDEPS)
	$(CC) $(UIFLAGS) -DCONFIG_SIGNAL_METER=0 -o $@ uiFlowTest.c $(UIAPP) -lz

uiFlowTestNoPowerMenu: uiFlowTest.c $(UIDEPS)
	$(CC) $(UIFLAGS) -DCONFIG_TX_POWER_MENU=0 -o $@ uiFlowTest.c $(UIAPP) -lz


TESTS   += uiFlowTestLcd
uiFlowTestLcd: uiFlowTest.c $(UIDEPS)
	$(CC) $(UIFLAGS) -DCONFIG_LCD_CLOCK=1 -o $@ uiFlowTest.c $(UIAPP) -lz

uiFlowTest: uiFlowTest.c $(UIDEPS) $(CORE)/p25/p25_parrot.h $(CORE)/dsp/tx_level.h
	$(CC) $(UIFLAGS) -DCONFIG_P25=1 -DCONFIG_P25_RX_SMOOTHING=1 -DCONFIG_P25_TX_AGC=1 -DCONFIG_TX_DC_BLOCK=1 -DCONFIG_TX_MIC_LIMITER=1 -DCONFIG_P25_PARROT=1 -DCONFIG_P25_TRUNK=1 -DCONFIG_NXDN=1 -DCONFIG_YSF=1 -DCONFIG_YSF_POSITION=1 -DCONFIG_YSF_VW=1 -DCONFIG_M17=1 -DCONFIG_MBE2400=1 -DCONFIG_DSTAR=1 -DCONFIG_RSSI_GRAPH=1 -DCONFIG_MIC_AUTO=1 -o $@ uiFlowTest.c $(UIAPP) -lz

# ... and with MDC-1200 PTT ID: the FM signaling ID rows in the channel editor, the setting, and the caller's ID on Home
TESTS   += uiFlowTestMdc
uiFlowTestMdc: uiFlowTest.c $(UIDEPS) $(CORE)/p25/p25_parrot.h $(CORE)/dsp/tx_level.h
	$(CC) $(UIFLAGS) -DCONFIG_P25=1 -DCONFIG_P25_TX_AGC=1 -DCONFIG_TX_DC_BLOCK=1 -DCONFIG_TX_MIC_LIMITER=1 -DCONFIG_P25_PARROT=1 -DCONFIG_P25_TRUNK=1 -DCONFIG_NXDN=1 -DCONFIG_YSF=1 -DCONFIG_YSF_POSITION=1 -DCONFIG_YSF_VW=1 -DCONFIG_M17=1 -DCONFIG_MDC1200=1 -DCONFIG_MDC1200_RX=1 -o $@ uiFlowTest.c $(UIAPP) -lz

# ... and with voice prompts: Settings > Sound's Voice prompts level and Callsigns rows, and given the English pack's
# hashes (voice_pack.py tr-fixture ALL), every screen title, row and value a crawl of the menus says has its clip
TESTS   += uiFlowTestVoice
uiFlowTestVoice: uiFlowTest.c $(UIDEPS) $(CORE)/p25/p25_parrot.h $(CORE)/dsp/tx_level.h
	$(CC) $(UIFLAGS) -DCONFIG_P25=1 -DCONFIG_P25_TX_AGC=1 -DCONFIG_TX_DC_BLOCK=1 -DCONFIG_TX_MIC_LIMITER=1 -DCONFIG_P25_PARROT=1 -DCONFIG_P25_TRUNK=1 -DCONFIG_NXDN=1 -DCONFIG_YSF=1 -DCONFIG_YSF_POSITION=1 -DCONFIG_YSF_VW=1 -DCONFIG_M17=1 -DCONFIG_VOICE_PROMPTS=1 -o $@ uiFlowTest.c $(UIAPP) -lz

TESTS   += uiFlowTestP25NoAgc
uiFlowTestP25NoAgc: uiFlowTest.c $(UIDEPS) $(CORE)/p25/p25_parrot.h $(CORE)/dsp/tx_level.h
	$(CC) $(UIFLAGS) -DCONFIG_P25=1 -DCONFIG_P25_TX_AGC=0 -DCONFIG_TX_MIC_LIMITER=1 -DCONFIG_TX_DC_BLOCK=1 -DCONFIG_P25_PARROT=1 -DCONFIG_P25_TRUNK=1 -DCONFIG_NXDN=1 -o $@ uiFlowTest.c $(UIAPP) -lz

# The same flows built as a radio with only a monochrome screen builds them (CONFIG_UI_COLOR=n): no color rows;
# without a translation (CONFIG_LANG_ES=n): no Language row, a stored Spanish is English; and with the backlight tests
# (CONFIG_BACKLIGHT_TEST=y, off in uiFlowTest): their screen, and the Advanced rows below it one further down; and
# without privacy (CONFIG_DMR_PRIVACY=n): Settings > Privacy dimmed; and without air band receive
# (CONFIG_AM_RX=n): no 8.33 kHz VFO step.
# uiFlowTest has P25 and NXDN (CONFIG_P25, CONFIG_NXDN) and this one not: their home screen flows run in the first
TESTS += uiFlowTestNoCallerLookup
uiFlowTestNoCallerLookup: uiFlowTest.c $(UIDEPS)
	$(CC) $(UIFLAGS) -DCONFIG_P25=1 -DCONFIG_P25_ID_LOOKUP=0 -DCONFIG_P25_TRUNK=1 -DCONFIG_NXDN=1 -o $@ uiFlowTest.c $(UIAPP) -lz

uiFlowTestNoColor: uiFlowTest.c $(UIDEPS)
	$(CC) $(UIFLAGS) -DCONFIG_UI_COLOR=0 -DCONFIG_LANG_ES=0 -DCONFIG_BACKLIGHT_TEST=1 -DCONFIG_DMR_PRIVACY=0 \
		-DCONFIG_AM_RX=0 -o $@ \
		uiFlowTest.c $(UIAPP) -lz

# ... and with the call screens and Home as RadioFoundry's: the callsign in the large font, no colors, no slope, one
# line for the last call heard
TESTS   += uiFlowTestPlainHome
# Number keys (CONFIG_HOME_KEYS): its test compares the Search setting with a build that has no such setting
HOMEKEYS := $(UIFLAGS) -DCONFIG_P25=1 -DCONFIG_NXDN=1 -DCONFIG_YSF=1 -DCONFIG_YSF_VW=1 -DCONFIG_M17=1
TESTS   += homeKeysTest homeKeysTestOff
homeKeysTest: homeKeysTest.c homeKeysTestOff $(UIDEPS)
	$(CC) $(HOMEKEYS) -DCONFIG_HOME_KEYS=1 -o $@ homeKeysTest.c $(UIAPP) -lz
homeKeysTestOff: homeKeysTest.c $(UIDEPS)
	$(CC) $(HOMEKEYS) -DCONFIG_HOME_KEYS=0 -o $@ homeKeysTest.c $(UIAPP) -lz
uiFlowTestPlainHome: uiFlowTest.c $(UIDEPS)
	$(CC) $(UIFLAGS) -DCONFIG_CALLER_BIG=0 -DCONFIG_SIGNAL_SLOPE=0 -DCONFIG_HOME_COLORS=0 -DCONFIG_HEARD_LIST=0 -DCONFIG_HOME_KEYS=0 -DCONFIG_MENU_GRID=0 -DCONFIG_P25=1 -DCONFIG_P25_RX_SMOOTHING=1 -DCONFIG_P25_TX_AGC=1 -DCONFIG_TX_DC_BLOCK=1 -DCONFIG_TX_MIC_LIMITER=1 -DCONFIG_P25_PARROT=1 -DCONFIG_P25_TRUNK=1 -DCONFIG_NXDN=1 -DCONFIG_YSF=1 -DCONFIG_YSF_POSITION=1 -DCONFIG_YSF_VW=1 -DCONFIG_M17=1 -DCONFIG_MBE2400=1 -DCONFIG_DSTAR=1 -o $@ uiFlowTest.c $(UIAPP) -lz

uiFlowTestTsq: uiFlowTest.c $(UIDEPS)
	$(CC) $(UIFLAGS) -DCONFIG_SQL_TONE_HOLD=1 -o $@ uiFlowTest.c $(UIAPP) -lz
uiFlowTestSatellite: uiFlowTest.c $(UIDEPS)
	$(CC) $(UIFLAGS) -DCONFIG_SATELLITE_TLE=1 -o $@ uiFlowTest.c $(UIAPP) -lz

# UI_LANG=<code> also builds that language in (CONFIG_LANG_<CODE>=1), so a gallery can render in a language that is
# off by default: make -B uiSim UI_LANG=fr (docs/dev/translating.md). The CJK face compiles to nothing without Chinese
UI_LANG_FLAG := $(if $(UI_LANG),-DCONFIG_LANG_$(shell echo '$(UI_LANG)' | tr a-z A-Z)=1)
# The hotspot screen with a raw air mode holding the radio (CONFIG_HOTSPOT_AIR, the screen's fields; no mode is linked)
# is in the gallery (as M17) and in the UI flows
uiSim: UIFLAGS += -DCONFIG_HOTSPOT_AIR=1
uiFlowTest: UIFLAGS += -DCONFIG_HOTSPOT_AIR=1
uiSim: uiSim.c $(UIDEPS) $(CJK)
	$(CC) $(UIFLAGS) $(UI_LANG_FLAG) -DCONFIG_SATELLITE_TLE=1 -DCONFIG_P25=1 -DCONFIG_P25_RX_SMOOTHING=1 -DCONFIG_TX_MIC_LIMITER=1 -DCONFIG_RSSI_GRAPH=1 \
		-o $@ uiSim.c $(UIAPP) $(CJK) -lz

uiSimParrot: uiSim.c $(UIDEPS) $(CJK) $(CORE)/p25/p25_parrot.h $(CORE)/dsp/tx_level.h
	$(CC) $(UIFLAGS) $(UI_LANG_FLAG) -DCONFIG_SATELLITE_TLE=1 -DCONFIG_P25=1 -DCONFIG_TX_MIC_LIMITER=1 -DCONFIG_TX_DC_BLOCK=1 -DCONFIG_P25_PARROT=1 -o $@ uiSim.c $(UIAPP) $(CJK) -lz

# The beep reel (tools/beep_reel.py). BEEP_DIR picks the beep.c and beep.h to build with, so CI can build the base
# commit's beeps for a before and after comparison. We copy that beep.h into out/beep/radio/ and put out/beep first on
# the include path, so beep.c and beepReel.c both use it instead of core/radio/beep.h, and beep_names.awk makes the
# list of beep names from it. The beep_dir file holds the last BEEP_DIR built and only changes when BEEP_DIR does, so
# switching to another directory forces a rebuild.
BEEP_DIR ?= $(CORE)/radio
BEEPINC := out/beep
TESTS   += beepReel

$(BEEPINC)/beep_dir: FORCE
	@mkdir -p $(BEEPINC)
	@echo '$(BEEP_DIR)' | cmp -s - $@ || echo '$(BEEP_DIR)' > $@
FORCE:
.PHONY: FORCE

beepReel: beepReel.c beep_names.awk $(UIDEPS) $(BEEP_DIR)/beep.c $(BEEP_DIR)/beep.h $(BEEPINC)/beep_dir
	mkdir -p $(BEEPINC)/radio
	cp $(BEEP_DIR)/beep.h $(BEEPINC)/radio/beep.h
	awk -f beep_names.awk $(BEEP_DIR)/beep.h > $(BEEPINC)/beep_names.h
	$(CC) -I$(BEEPINC) $(UIFLAGS) -o $@ beepReel.c $(UIAPP) $(BEEP_DIR)/beep.c -lz

# The highlight colors the gallery shows its color pages in: the list in .github/workflows/ui-gallery.yml, so the
# committed gallery and a pull request's before / after pictures show the same colors. Without the workflow file
# (Crucible deletes it), its list as last kept, so the gallery keeps its color pages
UI_GALLERY_COLORS ?= $(or $(shell sed -n 's/^ *UI_GALLERY_COLORS: *"\([^"]*\)".*/\1/p' $(ROOT)/.github/workflows/ui-gallery.yml 2>/dev/null),red yellow light_blue)

# The same with every air mode (CONFIG_NXDN, CONFIG_YSF, CONFIG_M17): the gallery's dual watch calls in those modes,
# kept out of uiSim so its other screens stay as they are
uiSimAir: uiSim.c $(UIDEPS) $(CJK)
	$(CC) $(UIFLAGS) $(UI_LANG_FLAG) -DCONFIG_SATELLITE_TLE=1 -DCONFIG_P25=1 -DCONFIG_TX_MIC_LIMITER=1 -DCONFIG_RSSI_GRAPH=1 \
		-DCONFIG_NXDN=1 -DCONFIG_YSF=1 -DCONFIG_YSF_POSITION=1 -DCONFIG_M17=1 -DCONFIG_MBE2400=1 -DCONFIG_DSTAR=1 -o $@ uiSim.c $(UIAPP) $(CJK) -lz

ui-gallery: uiSim uiSimParrot uiSimAir
	rm -rf $(ROOT)/docs/ux/screens/*/
	UI_GALLERY_COLORS="$(UI_GALLERY_COLORS)" ./uiSim --gallery $(ROOT)/docs/ux/screens
	./uiSimParrot --parrot-gallery $(ROOT)/docs/ux/screens
	./uiSimAir --air-gallery $(ROOT)/docs/ux/screens

# Contact sheets only (every screen of a display class on one page, to audit layouts), outside docs/: GEOM=128x64
ui-sheets: uiSim
	UI_GALLERY_COLORS="$(UI_GALLERY_COLORS)" ./uiSim --sheets out/sheets $(GEOM)

run: run-ui
run-ui: gfxTest gfxTestZh gfxFbEdgeTest i18nTest i18nTestNoLang i18nTestLetters i18nTestDefault uiFlowTest uiFlowTestNoCallerLookup uiFlowTestP25NoAgc uiFlowTestNoColor uiFlowTestMdc uiFlowTestVoice uiFlowTestSatellite uiFlowTestTsq uiFlowTestNoPowerMenu uiFlowTestNoSignalMeter uiFlowTestPlainHome homeKeysTest uiSim beepReel
	./gfxTest
	./gfxTestZh
	./gfxFbEdgeTest
	./i18nTest
	./i18nTestNoLang
	./i18nTestLetters
	./i18nTestDefault
	./uiFlowTest
	./uiFlowTestNoCallerLookup
	./uiFlowTestP25NoAgc
	./uiFlowTestNoColor
	./uiFlowTestMdc
	@# with the English pack's hashes, the menus' sentences (voice-prompts.md 10.2)
	@if command -v python3 > /dev/null; then python3 $(ROOT)/tools/voice_pack.py tr-fixture out/voice-tr-all.txt ALL && \
		./uiFlowTestVoice out/voice-tr-all.txt; else ./uiFlowTestVoice; echo "# menu sentences: skipped (no python3)"; fi
	./uiFlowTestNoPowerMenu
	./uiFlowTestNoSignalMeter
	./uiFlowTestPlainHome
	./homeKeysTest
	./uiFlowTestSatellite
	./uiFlowTestTsq
	./uiSim --layout
	./beepReel --out out/beep-reel --no-frames > /dev/null	# checks every beep has a scene and the scenes still run
.PHONY: run-ui ui-gallery ui-sheets

# AMBE+2 3600x2450 air frame FEC and interleaving (core/dmr/ambe), with vectors from the stock DM-1701 codec's FEC
# and the DMR voice glue between the call stack, the FEC, the vocoder and the audio driver (fakes)
TESTS   += ambeFecTest ambeVoiceTest ambeVoiceCaptureTest ambeVoiceLevelTest ambeVoiceDcTest ambeVoiceDcManualTest ambeVoiceAgc2Test ambeVoiceDeessTest

ambeFecTest: ambeFecTest.c $(CORE)/dmr/ambe/ambeFec.c $(CORE)/dmr/ambe/ambeFec.h
	$(CC) $(CFLAGS) -Wshadow -o $@ ambeFecTest.c $(CORE)/dmr/ambe/ambeFec.c

ambeVoiceTest: $(CORE)/audio/rx_agc.c $(CORE)/audio/rx_agc.h $(CORE)/dsp/speech_meter.h $(CORE)/dsp/tx_level.h $(CORE)/dsp/mic_gain.h ambeVoiceTest.c $(CORE)/dmr/ambe/ambeVoice.c $(CORE)/dmr/ambe/ambeVoice.h $(CORE)/dmr/ambe/ambeFec.c \
	       $(ROOT)/drivers/vocoder/ambe2_flags.h $(ROOT)/hal/hal_vocoder.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ $(CORE)/audio/rx_agc.c ambeVoiceTest.c $(CORE)/dmr/ambe/ambeVoice.c $(CORE)/radio/sigtone.c $(CORE)/radio/beep.c $(CORE)/dmr/ambe/ambeFec.c
# Exercise the shared fixed-gain limiter through the actual AMBE voice glue.
ambeVoiceLevelTest: $(CORE)/audio/rx_agc.c $(CORE)/audio/rx_agc.h $(CORE)/dsp/speech_meter.h $(CORE)/dsp/mic_gain.h ambeVoiceTest.c $(CORE)/dmr/ambe/ambeVoice.c $(CORE)/dmr/ambe/ambeVoice.h $(CORE)/dsp/tx_level.h $(CORE)/dmr/ambe/ambeFec.c
	$(CC) $(CFLAGS) -DCONFIG_TX_MIC_LIMITER=1 -I$(ROOT)/hal -Wshadow -o $@ $(CORE)/audio/rx_agc.c ambeVoiceTest.c $(CORE)/dmr/ambe/ambeVoice.c $(CORE)/radio/sigtone.c $(CORE)/radio/beep.c $(CORE)/dmr/ambe/ambeFec.c
# Microphone DC removal before the gain (CONFIG_TX_DC_BLOCK): with the leveler, and with manual gain only
AMBEDC  := $(CORE)/audio/rx_agc.c ambeVoiceTest.c $(CORE)/dmr/ambe/ambeVoice.c $(CORE)/radio/sigtone.c $(CORE)/radio/beep.c $(CORE)/dmr/ambe/ambeFec.c
ambeVoiceDcTest: $(AMBEDC) $(CORE)/dmr/ambe/ambeVoice.h $(CORE)/dsp/tx_level.h $(CORE)/dsp/mic_gain.h $(CORE)/dsp/dc_block.h
	$(CC) $(CFLAGS) -DCONFIG_TX_MIC_LIMITER=1 -DCONFIG_TX_DC_BLOCK=1 -I$(ROOT)/hal -Wshadow -o $@ $(AMBEDC)
# DMR's adaptive level revision 3 (CONFIG_TX_AGC2, core/dsp/tx_agc2.h) in place of the leveler's adaptive branch
ambeVoiceAgc2Test: $(AMBEDC) $(CORE)/dmr/ambe/ambeVoice.h $(CORE)/dsp/tx_level.h $(CORE)/dsp/tx_agc2.h $(CORE)/dsp/mic_gain.h $(CORE)/dsp/dc_block.h
	$(CC) $(CFLAGS) -DCONFIG_TX_MIC_LIMITER=1 -DCONFIG_TX_DC_BLOCK=1 -DCONFIG_TX_AGC2=1 -I$(ROOT)/hal -Wshadow -o $@ $(AMBEDC) $(CORE)/dsp/tx_voice_stage.c -lm
# ... with the de-esser after it (CONFIG_TX_DEESS, core/dsp/tx_deess.h): every tx_agc2 check again, then its own
ambeVoiceDeessTest: $(AMBEDC) $(CORE)/dmr/ambe/ambeVoice.h $(CORE)/dsp/tx_level.h $(CORE)/dsp/tx_agc2.h $(CORE)/dsp/tx_deess.h $(CORE)/dsp/mic_gain.h $(CORE)/dsp/dc_block.h
	$(CC) $(CFLAGS) -DCONFIG_TX_MIC_LIMITER=1 -DCONFIG_TX_DC_BLOCK=1 -DCONFIG_TX_AGC2=1 -DCONFIG_TX_DEESS=1 -I$(ROOT)/hal -Wshadow -o $@ $(AMBEDC) $(CORE)/dsp/tx_voice_stage.c -lm
ambeVoiceDcManualTest: $(AMBEDC) $(CORE)/dmr/ambe/ambeVoice.h $(CORE)/dsp/tx_level.h $(CORE)/dsp/mic_gain.h $(CORE)/dsp/dc_block.h
	$(CC) $(CFLAGS) -DCONFIG_TX_MIC_LIMITER=0 -DCONFIG_TX_DC_BLOCK=1 -I$(ROOT)/hal -Wshadow -o $@ $(AMBEDC)
# The same with the voice capture built (CONFIG_VOICE_CAPTURE)
ambeVoiceCaptureTest: $(CORE)/audio/rx_agc.c $(CORE)/audio/rx_agc.h $(CORE)/dsp/speech_meter.h $(CORE)/dsp/tx_level.h $(CORE)/dsp/mic_gain.h ambeVoiceTest.c $(CORE)/dmr/ambe/ambeVoice.c $(CORE)/dmr/ambe/ambeVoice.h $(CORE)/dmr/ambe/ambeFec.c \
	       $(ROOT)/drivers/vocoder/ambe2_flags.h $(ROOT)/hal/hal_vocoder.h
	$(CC) $(CFLAGS) -DCONFIG_VOICE_CAPTURE=1 -I$(ROOT)/hal -Wshadow -o $@ $(CORE)/audio/rx_agc.c ambeVoiceTest.c $(CORE)/dmr/ambe/ambeVoice.c \
	      $(CORE)/radio/sigtone.c $(CORE)/radio/beep.c $(CORE)/dmr/ambe/ambeFec.c

# DMR AES-256 voice decryption (core/dmr/dmrAes.c): FIPS-197, the MI words, a captured test call, the hook
TESTS   += dmrAesTest
dmrAesTest: dmrAesTest.c $(CORE)/dmr/dmrAes.c $(CORE)/dmr/dmrAes.h $(CORE)/dmr/dmrPrivacy.c $(CORE)/dmr/ambe/ambeFec.c
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ dmrAesTest.c $(CORE)/dmr/dmrAes.c $(CORE)/dmr/dmrPrivacy.c \
		$(CORE)/dmr/ambe/ambeFec.c
run: run-aes
run-aes: dmrAesTest
	./dmrAesTest

# The mic gain setting and the AMBE PCM calibration (core/radio/mic_gain.c)
TESTS   += micGainTest
micGainTest: micGainTest.c $(CORE)/radio/mic_gain.c $(CORE)/radio/mic_gain.h $(ROOT)/hal/hal_radio.h \
             $(CORE)/dsp/mic_gain.h $(CORE)/dmr/ambe/ambeVoice.h $(CORE)/p25/p25Voice.h
	$(CC) $(CFLAGS) -DCONFIG_P25=1 -DCONFIG_IMBE=1 -I$(ROOT)/hal -Wshadow -o $@ micGainTest.c $(CORE)/radio/mic_gain.c

# The DMR debug view must leave room for all existing fields in a single reply.
TESTS   += dmrViewTest dmrViewNoLimiterTest dmrViewNoProbeTest dmrViewDeessTest
DMRVIEW := dmrViewTest.c $(CORE)/debuglink/debuglink_view_dmr.c $(CORE)/debuglink/dl_fmt.c
dmrViewTest: DMRVIEW_FLAGS := -DCONFIG_TX_MIC_LIMITER=1 -DCONFIG_AUDIO_PROBE=1
dmrViewNoLimiterTest: DMRVIEW_FLAGS := -DCONFIG_AUDIO_PROBE=1
dmrViewNoProbeTest: DMRVIEW_FLAGS := -DCONFIG_TX_MIC_LIMITER=1 -DCONFIG_AUDIO_PROBE=0
# With tx_agc2 and the de-esser (CONFIG_TX_AGC2, CONFIG_TX_DEESS): their keys still fit one reply
dmrViewDeessTest: DMRVIEW_FLAGS := -DCONFIG_TX_MIC_LIMITER=1 -DCONFIG_AUDIO_PROBE=1 -DCONFIG_TX_DC_BLOCK=1 -DCONFIG_TX_AGC2=1 \
				   -DCONFIG_TX_DEESS=1
dmrViewTest dmrViewNoLimiterTest dmrViewNoProbeTest dmrViewDeessTest: $(DMRVIEW) $(wildcard $(CORE)/debuglink/*.h) $(CORE)/dmr/ambe/ambeVoice.h $(CORE)/dsp/mic_gain.h
	$(CC) $(CFLAGS) $(DMRVIEW_FLAGS) -I$(ROOT)/hal -Wshadow -o $@ $(DMRVIEW)

# The debug link's Tier III view sections (core/debuglink/debuglink_t3.c): each fits a reply at its widest
TESTS   += t3ViewTest
t3ViewTest: t3ViewTest.c $(CORE)/debuglink/debuglink_t3.c $(CORE)/debuglink/dl_fmt.c $(wildcard $(CORE)/debuglink/*.h) \
	    $(CORE)/radio/radio.h $(CORE)/radio/radio_trunk.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ t3ViewTest.c $(CORE)/debuglink/debuglink_t3.c $(CORE)/debuglink/dl_fmt.c

run: run-t3view
run-t3view: t3ViewTest
	./t3ViewTest
.PHONY: run-t3view

# The debug link's hardware options command (core/debuglink/debuglink_hwopt.c), with options and without
TESTS   += hwoptTest hwoptTestNone
HWOPTT  := hwoptTest.c $(CORE)/debuglink/debuglink_hwopt.c $(CORE)/debuglink/dl_fmt.c
HWOPTT_H := $(ROOT)/hal/hal_hwopt.h $(ROOT)/hal/board.h $(CORE)/debuglink/debuglink.h $(CORE)/debuglink/debuglink_proto.h
hwoptTest: $(HWOPTT) $(HWOPTT_H)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ $(HWOPTT)
hwoptTestNone: $(HWOPTT) $(HWOPTT_H)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DHWOPT_NONE_BOARD -o $@ $(HWOPTT)

run: run-hwopt
run-hwopt: hwoptTest hwoptTestNone
	./hwoptTest
	./hwoptTestNone
.PHONY: run-hwopt

# The debug link's PATUNE (transmit power tuning) against a fake board, and against a board without tuning
TESTS   += paTuneDlTest paTuneDlTestNone
PATUNET  := paTuneDlTest.c $(CORE)/debuglink/debuglink_patune.c $(CORE)/debuglink/dl_fmt.c
PATUNET_H := fuzz.h $(ROOT)/hal/hal_pa_tune.h $(ROOT)/hal/board.h $(CORE)/debuglink/debuglink.h $(CORE)/debuglink/debuglink_proto.h
paTuneDlTest: $(PATUNET) $(PATUNET_H)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_PA_LEVEL_GUIDE=1 -o $@ $(PATUNET)
paTuneDlTestNone: $(PATUNET) $(PATUNET_H)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DPATUNE_NONE_BOARD -o $@ $(PATUNET)

run: run-patune
run-patune: paTuneDlTest paTuneDlTestNone
	./paTuneDlTest
	./paTuneDlTestNone
.PHONY: run-patune
# The support info (core/support, docs/spec/support-info.md): SHA-256, the image hash, the hardware lines and the debug
# link's SUPPORT command, English only (no catalogs linked)
TESTS   += supportInfoTest
SUPPORTT := supportInfoTest.c $(CORE)/support/sha256.c $(CORE)/support/image_hash.c $(CORE)/support/support_info.c \
            $(CORE)/debuglink/debuglink_support.c $(CORE)/debuglink/dl_fmt.c $(CORE)/ui/fmt.c
supportInfoTest: $(SUPPORTT) $(wildcard $(CORE)/support/*.h) $(ROOT)/hal/board.h $(ROOT)/hal/hal_system.h $(ROOT)/hal/hal_flash.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_LANG_ES=0 -DCONFIG_LANG_IT=0 -DCONFIG_LANG_FR=0 -DCONFIG_LANG_ZH=0 \
		-o $@ $(SUPPORTT)
run: run-support
run-support: supportInfoTest
	./supportInfoTest
.PHONY: run-support
# The reference trim setting (core/radio/ref_trim.c): clamped, rounded to 100 ppb, to the board's hook
TESTS   += toneSearchTest
toneSearchTest: toneSearchTest.c $(CORE)/radio/tone_search.c $(CORE)/radio/tone_search.h $(CORE)/radio/tones.c
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ toneSearchTest.c $(CORE)/radio/tone_search.c $(CORE)/radio/tones.c
run: run-tonesearch
run-tonesearch: toneSearchTest
	./toneSearchTest
TESTS   += modeSearchTest
modeSearchTest: modeSearchTest.c $(CORE)/radio/mode_search.c $(CORE)/radio/mode_search.h
	$(CC) $(CFLAGS) -I$(CORE) -Wshadow -o $@ modeSearchTest.c $(CORE)/radio/mode_search.c
run: run-modesearch
run-modesearch: modeSearchTest
	./modeSearchTest
TESTS   += refTrimTest
refTrimTest: refTrimTest.c $(CORE)/radio/ref_trim.c $(CORE)/radio/ref_trim.h $(ROOT)/hal/hal_radio.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ refTrimTest.c $(CORE)/radio/ref_trim.c

# A speaker besides the body one (core/radio/speaker_out.c): the set masked to the board's outputs, to its hook
TESTS   += speakerOutTest
speakerOutTest: speakerOutTest.c $(CORE)/radio/speaker_out.c $(CORE)/radio/speaker_out.h $(ROOT)/hal/hal_radio.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ speakerOutTest.c $(CORE)/radio/speaker_out.c

# The crash log's record, its start-up side on a fake store, the packed report (core/crash/crash.c), and the UI's side
# of it with the report (core/ui/ui_svc_crash.c), the debug link's (core/debuglink/debuglink_crash.c)
TESTS   += crashTest
CRASHT  := crashTest.c $(CORE)/crash/crash.c $(CORE)/crash/crash_trace.c $(CORE)/ui/ui_svc_crash.c $(CORE)/debuglink/debuglink_crash.c \
	   $(CORE)/debuglink/dl_crash_view.c $(CORE)/debuglink/dl_fmt.c
crashTest: $(CRASHT) $(CORE)/crash/crash.h $(ROOT)/hal/hal_crash.h $(CORE)/ui/ui_svc.h $(CORE)/debuglink/debuglink.h \
	   $(CORE)/debuglink/debuglink_proto.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ $(CRASHT)

# Voice prompt packs (core/voice, docs/spec/voice-prompts.md): the IMA ADPCM decoder, the pack reader, the voice area
# check and the player on the beep path, then, when
# python3 is there, tools/voice_pack.py's fixture (synthesized WAVs, a pack, its decode) against the C decoder, and its
# say fixture (the clips the tool picks for each sentence) against the C sentence builder
TESTS   += voicePackTest
VOICEP  := voicePackTest.c $(CORE)/voice/ima_adpcm.c $(CORE)/voice/voice_pack.c $(CORE)/voice/voice_play.c \
	   $(CORE)/voice/voice_say.c $(CORE)/storage/storage.c $(CORE)/radio/beep.c
voicePackTest: $(VOICEP) $(wildcard $(CORE)/voice/*.h) $(CORE)/storage/storage.h $(CORE)/radio/beep.h
	$(CC) $(CFLAGS) $(FLASH_HAL) -DCONFIG_VOICE_PROMPTS=1 -o $@ $(VOICEP)

# Screen text for voice prompts (voice_text.c): the shown text's hash against the tool's, translated and English
# only, and the slot's torn read
VOICETX := voiceTextTest.c $(I18N) $(CORE)/voice/voice_pack.c $(CORE)/voice/ima_adpcm.c
voiceTextTest: $(VOICETX) $(LANG_H) $(CORE)/voice/voice_text.c $(CORE)/voice/voice_text.h
	$(CC) $(CFLAGS) $(CORE_HAL) -Iout/gen -DCONFIG_FONT_XL=1 -DFONT_BOTH -DCONFIG_VOICE_PROMPTS=1 -o $@ $(VOICETX)
voiceTextTestNoLang: $(VOICETX) $(LANG_H) $(CORE)/voice/voice_text.c $(CORE)/voice/voice_text.h
	$(CC) $(CFLAGS) $(CORE_HAL) -Iout/gen -DCONFIG_FONT_XL=1 -DFONT_BOTH -DCONFIG_VOICE_PROMPTS=1 -DCONFIG_LANG_ES=0 -o $@ $(VOICETX)
TESTS   += voiceTextTest voiceTextTestNoLang

run: run-voice
run-voice: voicePackTest voiceTextTest voiceTextTestNoLang
	@if command -v python3 > /dev/null; then rm -rf voice_fixture && python3 $(ROOT)/tools/voice_pack.py fixture voice_fixture && \
		python3 $(ROOT)/tools/voice_pack.py say-fixture voice_fixture && \
		python3 $(ROOT)/tools/voice_pack.py tr-fixture voice_fixture/tr.txt SET_LABEL_VOICE_PROMPTS VALUE_OFF \
			SET_LABEL_CALLSIGNS KEYFN_VALUE_SAY_STATUS APRS_LABEL_DISTANCE SHARE_BANNER_CHANNEL_FROM && \
		./voicePackTest voice_fixture && ./voiceTextTest voice_fixture/tr.txt && \
		./voiceTextTestNoLang voice_fixture/tr.txt && rm -rf voice_fixture; \
	else ./voicePackTest; ./voiceTextTest; ./voiceTextTestNoLang; echo "# voice_pack fixture: skipped (no python3)"; fi
.PHONY: run-voice

# The crash capture (core/crash/crash_capture.c) on a stand-in RTOS (stubs/crash_rtos/): the transmitter off first, with
# interrupts off, on every way in, before the store and the restart (docs/spec/crash-log.md 8); the task snapshot
TESTS   += crashCaptureTest
CRASHC  := crashCaptureTest.c $(CORE)/crash/crash_capture.c $(CORE)/crash/crash.c $(CORE)/debuglink/dl_fmt.c
crashCaptureTest: $(CRASHC) $(CORE)/crash/crash.h $(ROOT)/hal/hal_crash.h $(ROOT)/hal/board.h $(wildcard stubs/crash_rtos/*.h)
	$(CC) $(CFLAGS) -Istubs/crash_rtos -I$(ROOT)/hal -DCONFIG_TASK_STACKS=1 -Wshadow -o $@ $(CRASHC)

run: run-crash
run-crash: crashTest crashCaptureTest
	./crashTest
	./crashCaptureTest
	@if command -v python3 > /dev/null; then python3 $(ROOT)/tools/rfoundry_fault_trace.py --selftest; \
	else echo "# rfoundry_fault_trace selftest: skipped (no python3)"; fi
.PHONY: run-crash

# The DMR PA key-up (core/radio/pa_keyup.c): the boost and hold from the cal table's drives, the constants' checks
TESTS   += paKeyupTest
paKeyupTest: paKeyupTest.c $(CORE)/radio/pa_keyup.c $(CORE)/radio/pa_keyup.h
	$(CC) $(CFLAGS) -Wshadow -DCONFIG_DMR=1 -o $@ paKeyupTest.c $(CORE)/radio/pa_keyup.c

# The PA drive sweep (core/radio/pa_sweep.c): the grid's limits and what a run writes when
TESTS   += paSweepTest
paSweepTest: paSweepTest.c $(CORE)/radio/pa_sweep.c $(CORE)/radio/pa_sweep.h
	$(CC) $(CFLAGS) -Wshadow -o $@ paSweepTest.c $(CORE)/radio/pa_sweep.c

# The PA key run (core/radio/pa_keyrun.c): the request's limits and what a run writes when
TESTS   += paKeyrunTest
paKeyrunTest: paKeyrunTest.c $(CORE)/radio/pa_keyrun.c $(CORE)/radio/pa_keyrun.h
	$(CC) $(CFLAGS) -Wshadow -o $@ paKeyrunTest.c $(CORE)/radio/pa_keyrun.c

run: run-ambe
run-ambe: ambeFecTest ambeVoiceTest ambeVoiceCaptureTest ambeVoiceLevelTest ambeVoiceDcTest ambeVoiceDcManualTest ambeVoiceAgc2Test ambeVoiceDeessTest sigToneTest micGainTest refTrimTest speakerOutTest paKeyupTest paSweepTest paKeyrunTest dmrViewTest dmrViewNoLimiterTest dmrViewNoProbeTest dmrViewDeessTest
	./ambeFecTest
	./ambeVoiceTest
	./ambeVoiceLevelTest
	./ambeVoiceCaptureTest
	./ambeVoiceDcTest
	./ambeVoiceDcManualTest
	./ambeVoiceAgc2Test
	./ambeVoiceDeessTest
	./sigToneTest
	./micGainTest
	./dmrViewTest
	./dmrViewNoLimiterTest
	./dmrViewNoProbeTest
	./dmrViewDeessTest
	./refTrimTest
	./speakerOutTest
	./paKeyupTest
	./paSweepTest
	./paKeyrunTest
.PHONY: run-ambe

# The DMR voice call stack (core/dmr/call) against a simulated modem; LC coding cross-checked with sfr.c and dmrData.c
CALL    := dmrCallTest.c sim/dmr_sim_modem.c $(CORE)/dmr/call/dmr_call.c $(RXSEEN) $(CORE)/dmr/fec/dmrCach.c $(CORE)/dmr/call/dmr_lc.c $(CORE)/dmr/sfr.c $(DATA) $(FRAME) \
           $(CORE)/dmr/dmrPrivacy.c $(CORE)/dmr/dmrAes.c $(CORE)/dmr/ambe/ambeFec.c
TESTS   += dmrCallTest

dmrCallTest: $(CALL) $(wildcard $(CORE)/dmr/call/*.h sim/*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DHAS_SFR -DDMR_RX_TRACE=0 -o $@ $(CALL)

run: run-call
run-call: dmrCallTest
	./dmrCallTest
.PHONY: run-call

# The HR_C6000 DMR modem: register sequences, burst status decode, RX de-duplication, TX queue and slot scheduling
TESTS   += hrc6000DmrTest
HRCDMR  := $(ROOT)/drivers/modem/hrc_common
HRC6K   := $(ROOT)/drivers/modem/hrc6000

hrc6000DmrTest: hrc6000DmrTest.c $(HRCDMR)/hrc6000_dmr.c $(HRC6K)/hrc6000.c $(HRCDMR)/hrc.c $(HRCDMR)/hrc6000_dmr.h $(HRCDMR)/hrc_voice_seq.h $(HRCDMR)/hrc.h $(HRC6K)/hrc6000.h $(ROOT)/hal/hal_dmr_modem.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ hrc6000DmrTest.c $(HRCDMR)/hrc6000_dmr.c $(HRC6K)/hrc6000.c $(HRCDMR)/hrc.c \
		$(CORE)/dmr/fec/dmrFec.c $(CORE)/dmr/fec/dmrSoftComb.c $(CORE)/dmr/ambe/ambeFec.c

# The HR_C6000's FM TX tone generator: the 1750 Hz burst, roger beep and DTMF pairs, and what it gives back
TESTS   += hrc6000ToneTest
hrc6000ToneTest: hrc6000ToneTest.c $(HRCDMR)/hrc6000_dmr.c $(HRC6K)/hrc6000.c $(HRCDMR)/hrc.c $(HRCDMR)/hrc.h $(HRC6K)/hrc6000.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ hrc6000ToneTest.c $(HRCDMR)/hrc6000_dmr.c $(HRC6K)/hrc6000.c $(HRCDMR)/hrc.c \
		$(CORE)/dmr/fec/dmrFec.c $(CORE)/dmr/fec/dmrSoftComb.c $(CORE)/dmr/ambe/ambeFec.c

# The speaker path through the HR_C6000's prompt FIFO in the FM copy (#673): the sample ring and the chip's FIFO writes
TESTS   += promptFifoTest
promptFifoTest: promptFifoTest.c $(HRC6K)/hrc6000.c $(HRCDMR)/hrc.c $(HRCDMR)/hrc.h $(ROOT)/platform/stm32f4/hrc/pcm_ring.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ promptFifoTest.c $(HRC6K)/hrc6000.c $(HRCDMR)/hrc.c

run: run-modem
run-modem: hrc6000DmrTest hrc6000ToneTest promptFifoTest
	./hrc6000DmrTest
	./hrc6000ToneTest
	./promptFifoTest
.PHONY: run-modem

# The DMR receive chain: a model of the HR_C6000's reports through the slot engine, a batching board task and the call
# stack to the voice sink (every burst on air out once, in order, nothing concealed)
TESTS   += dmrRxChainTest
RXCHAIN := dmrRxChainTest.c $(HRCDMR)/hrc6000_dmr.c $(HRC6K)/hrc6000.c $(HRCDMR)/hrc.c $(CORE)/dmr/call/dmr_call.c $(RXSEEN) $(CORE)/dmr/fec/dmrCach.c \
           $(CORE)/dmr/sfr.c $(CORE)/dmr/call/dmr_lc.c $(CORE)/dmr/fec/dmrFec.c $(CORE)/dmr/fec/dmrSoftComb.c $(CORE)/dmr/ambe/ambeFec.c

dmrRxChainTest: $(RXCHAIN) $(HRCDMR)/hrc6000_dmr.h $(HRCDMR)/hrc.h $(HRC6K)/hrc6000.h $(ROOT)/hal/hal_dmr_modem.h $(wildcard $(CORE)/dmr/call/*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DDMR_RX_TRACE=1 -o $@ $(RXCHAIN)

# DMR data end to end: chip model -> slot engine -> call stack -> data service, and its answers back out the engine
TESTS   += dmrDataChainTest
DCHAIN  := dmrDataChainTest.c $(HRCDMR)/hrc6000_dmr.c $(HRC6K)/hrc6000.c $(HRCDMR)/hrc.c $(CORE)/dmr/call/dmr_call.c $(RXSEEN) $(CORE)/dmr/fec/dmrCach.c \
           $(CORE)/dmr/sfr.c \
           $(CORE)/dmr/call/dmr_lc.c $(DATA) $(FRAME) $(CORE)/dmr/dmrDataService.c $(CORE)/dmr/dmrLrrp.c \
           $(CORE)/dmr/dmr_emergency.c $(CORE)/dmr/zoneShare.c $(CORE)/dmr/zoneShareSvc.c $(CORE)/dmr/dmrAirQueue.c $(CORE)/dmr/ambe/ambeFec.c

dmrDataChainTest: $(DCHAIN) $(HRCDMR)/hrc6000_dmr.h $(ROOT)/hal/hal_dmr_modem.h $(wildcard $(CORE)/dmr/call/*.h) \
                  $(CORE)/dmr/dmrDataService.h $(CORE)/dmr/dmr_data_api.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DDMR_RX_TRACE=0 -o $@ $(DCHAIN) -lm

run: run-rxchain
run-rxchain: dmrRxChainTest dmrDataChainTest hrc7000RxChainTest
	./hrc7000RxChainTest
	./dmrRxChainTest
	./dmrDataChainTest
.PHONY: run-rxchain

# The MMDVM protocol and the simplex hotspot engine (core/hotspot), against a fake DMR modem and radio core, and the
# host link's rule for leaving hotspot mode (core/hostlink/hostlink_policy.c)
MMDVM   := mmdvmTest.c $(CORE)/hotspot/mmdvm.c $(CORE)/hotspot/hotspot.c $(CORE)/hotspot/hotspotUplink.c \
           $(CORE)/hotspot/hotspotData.c $(FRAME) $(CORE)/dmr/call/dmr_lc.c $(CORE)/hostlink/hostlink_policy.c \
           $(CORE)/radio/morse.c
TESTS   += mmdvmTest

mmdvmTest: $(MMDVM) $(wildcard $(CORE)/hotspot/*.h $(CORE)/hostlink/*.h $(CORE)/dmr/call/dmr_lc.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ $(MMDVM)

run: run-mmdvm
run-mmdvm: mmdvmTest
	./mmdvmTest

# The hotspot's M17 mode (CONFIG_HOTSPOT_M17, core/hotspot/hotspotM17.c, docs/spec/hotspot-m17.md) through mmdvm.c and
# hotspot.c on a made-up air interface provider, against core/m17's engine as the far radio; and the DMR suite again
# with the M17 mode built in but not registered (a host that never enables M17 sees nothing new)
HSM17F  := -DCONFIG_HOTSPOT_M17=1 -DCONFIG_AIR=1 -DCONFIG_M17=1
HSM17   := $(CORE)/hotspot/hotspotAir.c $(CORE)/hotspot/hotspotM17.c $(CORE)/air/air_session.c $(CORE)/air/air_framer.c
HSM17T  := hotspotM17Test.c $(HSM17) $(M17) $(CORE)/m17/m17_call.c $(CORE)/m17/m17_engine.c $(CORE)/air/air_voice.c $(FEC) $(CORE)/hotspot/mmdvm.c $(CORE)/hotspot/hotspot.c \
           $(CORE)/hotspot/hotspotUplink.c $(CORE)/hotspot/hotspotData.c $(FRAME) $(CORE)/dmr/call/dmr_lc.c
TESTS   += hotspotM17Test hotspotM17TestSplit mmdvmTestM17

hotspotM17Test: $(HSM17T) $(wildcard $(CORE)/hotspot/*.h $(CORE)/air/*.h $(CORE)/m17/*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow $(HSM17F) -o $@ $(HSM17T) -lm

hotspotM17Test hotspotM17TestSplit hotspotM17TestAir3: fuzz.h

mmdvmTestM17: $(MMDVM) $(HSM17) $(M17) $(FEC) $(wildcard $(CORE)/hotspot/*.h $(CORE)/air/*.h $(CORE)/m17/*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow $(HSM17F) -o $@ $(MMDVM) $(HSM17) $(M17) $(FEC)

run: run-hsm17
run-hsm17: hotspotM17Test hotspotM17TestSplit mmdvmTestM17
	./hotspotM17Test
	./hotspotM17TestSplit
	./mmdvmTestM17
.PHONY: run-hsm17

# The hotspot's NXDN mode (CONFIG_HOTSPOT_NXDN, core/hotspot/hotspotNxdn.c, docs/spec/hotspot-nxdn.md) through mmdvm.c
# and hotspot.c on a made-up air interface provider (and a rate-doubled one), against core/nxdn's engine as the far
# radio; the DMR suite again with the NXDN mode built in but not registered; and the NXDN suite again with the real
# SFR built in (hotspotNxdnTestSfr): the SFR stays off while NXDN holds the radio (docs/spec/hotspot-air.md 3)
HSNXF   := -DCONFIG_HOTSPOT_NXDN=1 -DCONFIG_AIR=1 -DCONFIG_NXDN=1
HSNX    := $(CORE)/hotspot/hotspotAir.c $(CORE)/hotspot/hotspotNxdn.c $(CORE)/air/air_session.c $(CORE)/air/air_framer.c \
           $(NXDN) $(CORE)/dmr/ambe/ambeFec.c $(FEC)
HSNXT   := hotspotNxdnTest.c $(HSNX) $(CORE)/nxdn/nxdn_engine.c $(CORE)/air/air_voice.c $(CORE)/hotspot/mmdvm.c \
           $(CORE)/hotspot/hotspot.c $(CORE)/hotspot/hotspotUplink.c $(CORE)/hotspot/hotspotData.c $(FRAME) \
           $(CORE)/dmr/call/dmr_lc.c
TESTS   += hotspotNxdnTest mmdvmTestNxdn hotspotNxdnTestSfr

hotspotNxdnTest: $(HSNXT) $(wildcard $(CORE)/hotspot/*.h $(CORE)/air/*.h $(CORE)/nxdn/*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow $(HSNXF) -o $@ $(HSNXT) -lm

hotspotNxdnTestSfr: $(HSNXT) $(CORE)/hotspot/hotspotSfr.c $(CORE)/dmr/sfrRunner.c $(CORE)/dmr/sfr.c \
		    $(wildcard $(CORE)/hotspot/*.h $(CORE)/air/*.h $(CORE)/nxdn/*.h $(CORE)/dmr/sfr*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow $(HSNXF) -DCONFIG_SFR=1 -DHSNX_REAL_SFR=1 -o $@ $(HSNXT) $(CORE)/hotspot/hotspotSfr.c \
		$(CORE)/dmr/sfrRunner.c $(CORE)/dmr/sfr.c -lm

mmdvmTestNxdn: $(MMDVM) $(HSNX) $(wildcard $(CORE)/hotspot/*.h $(CORE)/air/*.h $(CORE)/nxdn/*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow $(HSNXF) -o $@ $(MMDVM) $(HSNX)

run: run-hsnxdn
run-hsnxdn: hotspotNxdnTest mmdvmTestNxdn hotspotNxdnTestSfr
	./hotspotNxdnTest
	./hotspotNxdnTestSfr
	./mmdvmTestNxdn
.PHONY: run-hsnxdn

# The hotspot's YSF mode (CONFIG_HOTSPOT_YSF, core/hotspot/hotspotYsf.c, docs/spec/hotspot-ysf.md) through mmdvm.c and
# hotspot.c on a made-up air interface provider, against core/ysf's engine as the far radio; the DMR suite again with
# the YSF mode built in but not registered; and the YSF suite again with the real SFR built in (hotspotYsfTestSfr)
HSYSF   := -DCONFIG_HOTSPOT_YSF=1 -DCONFIG_AIR=1 -DCONFIG_YSF=1
HSYS    := $(CORE)/hotspot/hotspotAir.c $(CORE)/hotspot/hotspotYsf.c $(CORE)/air/air_session.c $(CORE)/air/air_framer.c \
           $(YSF) $(CORE)/dmr/ambe/ambeFec.c $(FEC)
HSYST   := hotspotYsfTest.c $(HSYS) $(CORE)/ysf/ysf_engine.c $(CORE)/air/air_voice.c $(CORE)/hotspot/mmdvm.c \
           $(CORE)/hotspot/hotspot.c $(CORE)/hotspot/hotspotUplink.c $(CORE)/hotspot/hotspotData.c $(FRAME) \
           $(CORE)/dmr/call/dmr_lc.c
TESTS   += hotspotYsfTest mmdvmTestYsf hotspotYsfTestSfr

hotspotYsfTest: $(HSYST) $(wildcard $(CORE)/hotspot/*.h $(CORE)/air/*.h $(CORE)/ysf/*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow $(HSYSF) -o $@ $(HSYST) -lm

hotspotYsfTestSfr: $(HSYST) $(CORE)/hotspot/hotspotSfr.c $(CORE)/dmr/sfrRunner.c $(CORE)/dmr/sfr.c \
		   $(wildcard $(CORE)/hotspot/*.h $(CORE)/air/*.h $(CORE)/ysf/*.h $(CORE)/dmr/sfr*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow $(HSYSF) -DCONFIG_SFR=1 -DHSYS_REAL_SFR=1 -o $@ $(HSYST) \
		$(CORE)/hotspot/hotspotSfr.c $(CORE)/dmr/sfrRunner.c $(CORE)/dmr/sfr.c -lm

mmdvmTestYsf: $(MMDVM) $(HSYS) $(wildcard $(CORE)/hotspot/*.h $(CORE)/air/*.h $(CORE)/ysf/*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow $(HSYSF) -o $@ $(MMDVM) $(HSYS)

run: run-hsysf
run-hsysf: hotspotYsfTest mmdvmTestYsf hotspotYsfTestSfr
	./hotspotYsfTest
	./hotspotYsfTestSfr
	./mmdvmTestYsf
.PHONY: run-hsysf

# The hotspot's D-STAR mode (CONFIG_HOTSPOT_DSTAR, core/hotspot/hotspotDstar.c, docs/spec/hotspot-dstar.md) through
# mmdvm.c and hotspot.c on a made-up air interface provider, against core/dstar's engine as the far radio; the DMR
# suite again with the D-STAR mode built in but not registered; and the D-STAR suite again with the real SFR built in
HSDSF   := -DCONFIG_HOTSPOT_DSTAR=1 -DCONFIG_AIR=1 -DCONFIG_DSTAR=1 -DCONFIG_P25=1 -DCONFIG_MBE2400=1
HSDS    := $(CORE)/hotspot/hotspotAir.c $(CORE)/hotspot/hotspotDstar.c $(CORE)/air/air_session.c $(CORE)/air/air_framer.c \
           $(CORE)/dstar/dstar_frame.c $(FEC)
HSDST   := hotspotDstarTest.c $(HSDS) $(CORE)/dstar/dstar_stream.c $(CORE)/dstar/dstar_engine.c $(CORE)/dstar/dstar_tx.c \
           $(CORE)/air/air_voice.c $(CORE)/hotspot/mmdvm.c $(CORE)/hotspot/hotspot.c $(CORE)/hotspot/hotspotUplink.c \
           $(CORE)/hotspot/hotspotData.c $(FRAME) $(CORE)/dmr/call/dmr_lc.c $(CORE)/dmr/ambe/ambeFec.c
TESTS   += hotspotDstarTest mmdvmTestDstar hotspotDstarTestSfr

hotspotDstarTest: $(HSDST) $(wildcard $(CORE)/hotspot/*.h $(CORE)/air/*.h $(CORE)/dstar/*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow $(HSDSF) -o $@ $(HSDST) -lm

hotspotDstarTestSfr: $(HSDST) $(CORE)/hotspot/hotspotSfr.c $(CORE)/dmr/sfrRunner.c $(CORE)/dmr/sfr.c \
		     $(wildcard $(CORE)/hotspot/*.h $(CORE)/air/*.h $(CORE)/dstar/*.h $(CORE)/dmr/sfr*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow $(HSDSF) -DCONFIG_SFR=1 -DHSDS_REAL_SFR=1 -o $@ $(HSDST) \
		$(CORE)/hotspot/hotspotSfr.c $(CORE)/dmr/sfrRunner.c $(CORE)/dmr/sfr.c -lm

mmdvmTestDstar: $(MMDVM) $(HSDS) $(wildcard $(CORE)/hotspot/*.h $(CORE)/air/*.h $(CORE)/dstar/*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow $(HSDSF) -o $@ $(MMDVM) $(HSDS)

run: run-hsdstar
run-hsdstar: hotspotDstarTest mmdvmTestDstar hotspotDstarTestSfr
	./hotspotDstarTest
	./hotspotDstarTestSfr
	./mmdvmTestDstar
.PHONY: run-hsdstar

# The M17, NXDN, YSF and D-STAR suites built as the radios ship them, with every raw air mode on: YSF built in changes
# the shared layer for every mode (the frame buffer, the ring, the uplink queue's depth and the lent memory)
HSAIR3F := -DCONFIG_AIR=1 -DCONFIG_HOTSPOT_M17=1 -DCONFIG_M17=1 -DCONFIG_HOTSPOT_NXDN=1 -DCONFIG_NXDN=1 \
           -DCONFIG_HOTSPOT_YSF=1 -DCONFIG_YSF=1 -DCONFIG_HOTSPOT_DSTAR=1 -DCONFIG_DSTAR=1 -DCONFIG_P25=1 \
           -DCONFIG_MBE2400=1
TESTS   += hotspotM17TestAir3 hotspotNxdnTestAir3 hotspotDstarTestAir3

hotspotDstarTestAir3: $(HSDST) $(wildcard $(CORE)/hotspot/*.h $(CORE)/air/*.h $(CORE)/dstar/*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow $(HSAIR3F) -o $@ $(HSDST) -lm

hotspotM17TestAir3: $(HSM17T) $(wildcard $(CORE)/hotspot/*.h $(CORE)/air/*.h $(CORE)/m17/*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow $(HSAIR3F) -o $@ $(HSM17T) -lm

hotspotNxdnTestAir3: $(HSNXT) $(wildcard $(CORE)/hotspot/*.h $(CORE)/air/*.h $(CORE)/nxdn/*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow $(HSAIR3F) -o $@ $(HSNXT) -lm

run: run-hsair3
run-hsair3: hotspotM17TestAir3 hotspotNxdnTestAir3 hotspotDstarTestAir3
	./hotspotM17TestAir3
	./hotspotNxdnTestAir3
	./hotspotDstarTestAir3
.PHONY: run-hsair3

# The hotspot's SFR mode (core/hotspot/hotspotSfr.c on core/dmr/sfrRunner.c and sfr.c) through mmdvm.c and hotspot.c,
# against the simulated modem
HSFR    := hotspotSfrTest.c $(CORE)/hotspot/hotspotSfr.c $(CORE)/dmr/sfrRunner.c $(CORE)/dmr/sfr.c \
           $(CORE)/hotspot/mmdvm.c $(CORE)/hotspot/hotspot.c $(CORE)/hotspot/hotspotUplink.c $(CORE)/hotspot/hotspotData.c \
           $(FRAME) $(CORE)/dmr/call/dmr_lc.c sim/dmr_sim_modem.c $(CORE)/dmr/ambe/ambeFec.c
TESTS   += hotspotSfrTest

hotspotSfrTest: $(HSFR) $(wildcard $(CORE)/hotspot/*.h $(CORE)/dmr/sfr*.h sim/*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DCONFIG_SFR=1 -o $@ $(HSFR)

run: run-hsfr
run-hsfr: hotspotSfrTest
	./hotspotSfrTest
.PHONY: run-mmdvm

# The split duplex extension (CONFIG_HOTSPOT_SPLIT, docs/spec/split-duplex.md): the CACH / short LC coding against
# the standard's tables, the continuous outbound, the RX half's labels, the roles through mmdvm.c and hotspot.c on the
# simulated split modem; and the standard-host suites again with the extension built in and registered (nothing a
# host that never sends 0xD6 can see changes but the version suffix)
SPLITF  := -DCONFIG_HOTSPOT_SPLIT=1
SPLIT   := $(CORE)/hotspot/hotspotSplit.c $(CORE)/dmr/bsOutbound.c $(CORE)/dmr/slotEpoch.c $(CORE)/dmr/fec/dmrCach.c
SPLITT  := splitDuplexTest.c $(SPLIT) sim/split_sim_modem.c $(CORE)/hotspot/mmdvm.c $(CORE)/hotspot/hotspot.c \
           $(CORE)/hotspot/hotspotUplink.c $(CORE)/hotspot/hotspotData.c $(FRAME) $(CORE)/dmr/call/dmr_lc.c \
           $(CORE)/debuglink/debuglink_split.c $(CORE)/debuglink/dl_fmt.c
TESTS   += splitDuplexTest mmdvmTestSplit hotspotSfrTestSplit hrc6000BsTest hrc6000DmrTestSplit
SPLITH  := $(wildcard $(CORE)/hotspot/*.h $(CORE)/dmr/bsOutbound.h $(CORE)/dmr/slotEpoch.h $(CORE)/dmr/fec/*.h sim/*.h) \
           $(ROOT)/hal/hal_dmr_modem.h

splitDuplexTest: $(SPLITT) $(SPLITH)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow $(SPLITF) -o $@ $(SPLITT)

mmdvmTestSplit: $(MMDVM) $(SPLIT) $(SPLITH)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow $(SPLITF) -o $@ $(MMDVM) $(SPLIT)

# hotspotM17Test (above) with the split duplex extension built in: a role can't start while M17 holds the radio
hotspotM17TestSplit: $(HSM17T) $(SPLIT) $(wildcard $(CORE)/hotspot/*.h $(CORE)/air/*.h $(CORE)/m17/*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow $(HSM17F) $(SPLITF) -o $@ $(HSM17T) $(SPLIT) -lm

hotspotSfrTestSplit: $(HSFR) $(SPLIT) $(SPLITH)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DCONFIG_SFR=1 $(SPLITF) -o $@ $(HSFR) $(SPLIT)

# The simulated pair (tests/host/splitPairTest.py): one radio per splitSim process, two in lockstep virtual time with
# tools/split_duplex_host.py as the host; run when python3 is there
SPLITSIM := sim/splitSim.c $(SPLIT) sim/split_sim_modem.c $(CORE)/hotspot/mmdvm.c $(CORE)/hotspot/hotspot.c \
            $(CORE)/hotspot/hotspotUplink.c $(CORE)/hotspot/hotspotData.c $(FRAME) $(CORE)/dmr/call/dmr_lc.c
TESTS   += splitSim
splitSim: $(SPLITSIM) $(SPLITH)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Isim -Wshadow $(SPLITF) -o $@ $(SPLITSIM)

# The HR_C6000 BS outbound (drivers/modem/hrc_common/hrc6000_bs.c), and the slot engine's suite again with its hooks built in
HRCBS   := $(HRCDMR)/hrc6000_bs.c $(HRCDMR)/hrc6000_dmr.c $(HRC6K)/hrc6000.c $(HRCDMR)/hrc.c $(CORE)/dmr/fec/dmrFec.c $(CORE)/dmr/fec/dmrSoftComb.c $(CORE)/dmr/ambe/ambeFec.c
hrc6000BsTest: hrc6000BsTest.c $(HRCBS) $(wildcard $(HRCDMR)/*.h) $(ROOT)/hal/hal_dmr_modem.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow $(SPLITF) -o $@ hrc6000BsTest.c $(HRCBS)

hrc6000DmrTestSplit: hrc6000DmrTest.c $(HRCBS) $(wildcard $(HRCDMR)/*.h) $(ROOT)/hal/hal_dmr_modem.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow $(SPLITF) -o $@ hrc6000DmrTest.c $(HRCBS)

run: run-split
run-split: splitDuplexTest mmdvmTestSplit hotspotSfrTestSplit hrc6000BsTest hrc6000DmrTestSplit splitSim
	./splitDuplexTest
	./mmdvmTestSplit
	./hotspotSfrTestSplit
	./hrc6000BsTest
	./hrc6000DmrTestSplit
	@if command -v python3 > /dev/null; then python3 sim/splitPairTest.py ./splitSim && \
		python3 sim/splitBridgeTest.py ./splitSim && \
		python3 $(ROOT)/tools/bench/dmr_cach.py selftest; \
	else echo "# splitPairTest, splitBridgeTest, dmr_cach selftest: skipped (no python3)"; fi
.PHONY: run-split

# The debug link's portable parts: printf subset, CRC, frame parser / dispatcher, dlog ring, packed screenshots
# (core/debuglink)
DLINK   := debuglinkTest.c $(CORE)/debuglink/dl_frame.c $(CORE)/debuglink/dl_fmt.c $(CORE)/debuglink/dlog.c \
	$(CORE)/debuglink/dl_chip.c $(CORE)/debuglink/dl_shot.c $(CORE)/debuglink/debuglink_usb_net.c \
	$(CORE)/settings/settings.c $(CORE)/storage/storage.c sim/sim_flash.c $(CORE)/cps/cps_lz4.c
TESTS   += debuglinkTest

debuglinkTest: $(DLINK) $(wildcard $(CORE)/debuglink/*.h) $(ROOT)/platform/stm32f4/mem_window.h \
		$(ROOT)/platform/hrc7000/mem_window.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DDLOG_NO_RTOS -DCONFIG_USB_NETWORK=1 \
		-DCONFIG_DMR_CONTROL_STATION=1 -o $@ $(DLINK)

run: run-debuglink
run-debuglink: debuglinkTest dlDmripTest
	./debuglinkTest
	./dlDmripTest
.PHONY: run-debuglink

# The debug link over the air, its pure parts: SipHash, the datagram and addressing, replay, the air policy, the
# detour's items and runner (core/debuglink/dl_dmrip.c), GET_VIEW's page (dl_fmt.c)
TESTS   += dlDmripTest
dlDmripTest: dlDmripTest.c $(CORE)/debuglink/dl_dmrip.c $(CORE)/debuglink/dl_dmrip.h $(CORE)/debuglink/dl_frame.c \
		$(CORE)/debuglink/dl_fmt.c
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ dlDmripTest.c $(CORE)/debuglink/dl_dmrip.c $(CORE)/debuglink/dl_frame.c \
		$(CORE)/debuglink/dl_fmt.c

# The runtime RAM-monitor loader's portable state machine (core/stubentry/stub_load.c, CONFIG_STUB_ENTRY)
TESTS   += stubEntryTest
stubEntryTest: stubEntryTest.c $(CORE)/stubentry/stub_load.c $(CORE)/stubentry/stub_load.h $(CORE)/debuglink/dl_frame.h \
		$(ROOT)/stub/stm32f4/f4stub_header.h
	$(CC) $(CFLAGS) -Wshadow -I$(ROOT)/stub/stm32f4 -o $@ stubEntryTest.c $(CORE)/stubentry/stub_load.c

run: run-stubEntry
run-stubEntry: stubEntryTest
	./stubEntryTest
.PHONY: run-stubEntry

# The stub entry on the wire: golden replies through the debug link's dispatch and the stub entry's own listener
# (core/stubentry/stub_link.c, the build without the debug link), framing from core/debuglink/dl_frame.c
SLINK   := stubLinkTest.c $(CORE)/stubentry/stub_load.c $(CORE)/stubentry/stub_link.c $(CORE)/debuglink/dl_frame.c
TESTS   += stubLinkTest
stubLinkTest: $(SLINK) $(wildcard $(CORE)/stubentry/*.h) $(CORE)/debuglink/dl_frame.h
	$(CC) $(CFLAGS) -Wshadow -o $@ $(SLINK)

run: run-stubLink
run-stubLink: stubLinkTest
	./stubLinkTest
.PHONY: run-stubLink

# The debug link's tasks view section: each task's least free stack (core/debuglink/debuglink_view_tasks.c; the
# kernel's task table is faked)
TSTACK  := taskStackTest.c $(CORE)/debuglink/debuglink_view_tasks.c $(CORE)/debuglink/dl_fmt.c
TESTS   += taskStackTest
taskStackTest: $(TSTACK) $(CORE)/debuglink/debuglink.h $(CORE)/app/task_stack.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_TASK_STACKS=1 -o $@ $(TSTACK)

run: run-taskStack
run-taskStack: taskStackTest
	./taskStackTest
.PHONY: run-taskStack

# The temperature sensors' framework: curves, the board's sensors read (core/app/temp.c, hal_temp.h)
TEMPT   := tempTest.c $(CORE)/app/temp.c
TESTS   += tempTest
tempTest: $(TEMPT) $(CORE)/app/temp.h $(ROOT)/hal/hal_temp.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ $(TEMPT)

run: run-temp
run-temp: tempTest
	./tempTest
.PHONY: run-temp

# The hardware watchdog's portable side: the idle task's feed, the longest idle gap, the bench starve (core/app/
# watchdog.c), the debug link's watchdog section and DL_CMD_WATCHDOG (core/debuglink/debuglink_watchdog.c). The
# platform, the clock, the radio's view and the log are faked; watchdog_stub/ holds the stand-in FreeRTOS headers
WDOG    := watchdogTest.c $(CORE)/app/watchdog.c $(CORE)/debuglink/debuglink_watchdog.c $(CORE)/debuglink/dl_fmt.c
TESTS   += watchdogTest
watchdogTest: $(WDOG) $(CORE)/app/watchdog.h $(ROOT)/hal/hal_watchdog.h $(CORE)/debuglink/debuglink.h \
              $(CORE)/debuglink/debuglink_proto.h $(wildcard watchdog_stub/*.h)
	$(CC) $(CFLAGS) -Iwatchdog_stub -I$(ROOT)/hal -Wshadow -DCONFIG_WATCHDOG=1 -o $@ $(WDOG)

run: run-watchdog
run-watchdog: watchdogTest
	./watchdogTest
.PHONY: run-watchdog

# DL_CMD_RX2, the second receiver's SoC on the debug link (core/debuglink/debuglink_rx2.c): the board, clock, radio
# view and log are faked; watchdog_stub/ holds the stand-in FreeRTOS headers
RX2DL   := debuglinkRx2Test.c $(CORE)/debuglink/debuglink_rx2.c
TESTS   += debuglinkRx2Test
debuglinkRx2Test: $(RX2DL) $(ROOT)/hal/hal_rx2.h $(CORE)/debuglink/debuglink.h $(CORE)/debuglink/debuglink_proto.h
	$(CC) $(CFLAGS) -Iwatchdog_stub -I$(ROOT)/hal -Wshadow -o $@ $(RX2DL)

run: run-debuglinkRx2
run-debuglinkRx2: debuglinkRx2Test
	./debuglinkRx2Test
.PHONY: run-debuglinkRx2

# A second SoC's own debug link server (core/rx2/rx2_dl.c, rx2-link.md 2.3): the main SoC's reply layouts, READ_MEM's
# windows, the restart's token, the restart and crash tests only after the reply, the log ring, CHIP_REG. Board and
# clock faked
RX2SRV  := rx2DlTest.c $(CORE)/rx2/rx2_dl.c $(CORE)/debuglink/dl_fmt.c $(CORE)/debuglink/dlog.c $(CORE)/debuglink/dl_chip.c \
	   $(CORE)/debuglink/dl_crash_view.c $(CORE)/debuglink/dl_mem.c $(CORE)/debuglink/dl_mem_target.c \
	   $(CORE)/debuglink/debuglink_chipreg.c
TESTS   += rx2DlTest
rx2DlTest: $(RX2SRV) $(CORE)/rx2/rx2_dl.h $(CORE)/rx2/rx2_link.h $(CORE)/debuglink/debuglink_proto.h $(ROOT)/hal/hal_system.h
	$(CC) $(CFLAGS) -Iwatchdog_stub -I$(ROOT)/hal -Wshadow -DDLOG_NO_RTOS -DCONFIG_RX2_DL_SERVER=1 -DCONFIG_CRASH_LOG=0 \
		-o $@ $(RX2SRV)

run: run-rx2Dl
run-rx2Dl: rx2DlTest
	./rx2DlTest
.PHONY: run-rx2Dl
# DL_CMD_CHIP_REG, RF chip and SoC registers and peek and poke on the debug link (core/debuglink/debuglink_chipreg.c): the board's hooks
# and the transmit check are faked
CHIPREG := debuglinkChipRegTest.c $(CORE)/debuglink/debuglink_chipreg.c
TESTS   += debuglinkChipRegTest
debuglinkChipRegTest: $(CHIPREG) $(ROOT)/hal/board.h $(ROOT)/hal/hal_system.h $(CORE)/debuglink/debuglink.h \
		$(CORE)/debuglink/debuglink_proto.h
	$(CC) $(CFLAGS) -Iwatchdog_stub -I$(ROOT)/hal -Wshadow -DCONFIG_DEBUG_MEM=1 -o $@ $(CHIPREG)

run: run-debuglinkChipReg
run-debuglinkChipReg: debuglinkChipRegTest
	./debuglinkChipRegTest
.PHONY: run-debuglinkChipReg

# DL_CMD_DMR_DATA's IP operations (core/debuglink/debuglink_dmr_data.c): the settings' gateway ID and IP_SEND's parsing
DLDATA  := debuglinkDmrDataTest.c $(CORE)/debuglink/debuglink_dmr_data.c $(CORE)/codeplug/codeplug_keys.c $(CORE)/debuglink/dl_fmt.c $(DATA)
TESTS   += debuglinkDmrDataTest
debuglinkDmrDataTest: $(DLDATA) $(CORE)/debuglink/debuglink.h $(CORE)/debuglink/debuglink_proto.h $(CORE)/dmr/ipGateway.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_DMR_IP_GATEWAY=1 -DCONFIG_DMR_EMERGENCY=0 -o $@ $(DLDATA)

run: run-debuglinkDmrData
run-debuglinkDmrData: debuglinkDmrDataTest
	./debuglinkDmrDataTest
.PHONY: run-debuglinkDmrData

# The flash stubs' shared protocol engine (stub/common/stubeng.c) with the STM32F4 target's board record check
# (stub/stm32f4/f4stub_board.c, docs/spec/stub-stm32f4.md)
F4STUB_SRC := $(ROOT)/stub/common/stubeng.c $(ROOT)/stub/stm32f4/f4stub_board.c
F4STUB_H   := $(ROOT)/stub/common/stubeng.h $(ROOT)/stub/stm32f4/f4stub.h $(ROOT)/stub/stm32f4/f4stub_header.h \
	      $(ROOT)/stub/stm32f4/f4stub_tx.h
F4STUB_INC := -I$(ROOT)/stub/common -I$(ROOT)/stub/stm32f4
TESTS   += f4stubTest
f4stubTest: f4stubTest.c $(F4STUB_SRC) $(F4STUB_H)
	$(CC) $(CFLAGS) -Wshadow $(F4STUB_INC) -o $@ f4stubTest.c $(F4STUB_SRC)

TESTS   += f4stubSim
f4stubSim: f4stubSim.c $(F4STUB_SRC) $(F4STUB_H)
	$(CC) $(CFLAGS) -Wshadow $(F4STUB_INC) -o $@ f4stubSim.c $(F4STUB_SRC)

run: run-f4stub
run-f4stub: f4stubTest f4stubSim
	./f4stubTest
	python3 f4stub_wire_check.py ./f4stubSim
.PHONY: run-f4stub

# stub/stubtool.py's frame body read: a slow link completes, a stalled one fails within the inactivity time
run: run-stubtool-frame
run-stubtool-frame:
	python3 stubtool_frame_check.py
.PHONY: run-stubtool-frame
# The GD32F30x stub's portable parts with the same engine (stub/gd32f30x/gd32stub_board.c, docs/spec/stub-gd32f30x.md)
GD32STUB_SRC := $(ROOT)/stub/common/stubeng.c $(ROOT)/stub/gd32f30x/gd32stub_board.c
GD32STUB_H   := $(ROOT)/stub/common/stubeng.h $(ROOT)/stub/gd32f30x/gd32stub.h $(ROOT)/stub/gd32f30x/gd32stub_header.h \
	$(ROOT)/stub/stm32f4/f4stub_header.h
TESTS   += gd32stubTest
gd32stubTest: gd32stubTest.c $(GD32STUB_SRC) $(GD32STUB_H)
	$(CC) $(CFLAGS) -Wshadow -I$(ROOT)/stub/common -I$(ROOT)/stub/gd32f30x -I$(ROOT)/stub/stm32f4 -o $@ gd32stubTest.c \
		$(GD32STUB_SRC)

TESTS   += gd32stubSim
gd32stubSim: gd32stubSim.c $(GD32STUB_SRC) $(GD32STUB_H)
	$(CC) $(CFLAGS) -Wshadow -I$(ROOT)/stub/common -I$(ROOT)/stub/gd32f30x -o $@ gd32stubSim.c $(GD32STUB_SRC)

run: run-gd32stub
run-gd32stub: gd32stubTest gd32stubSim
	./gd32stubTest
	python3 f4stub_wire_check.py --gd32 ./gd32stubSim
.PHONY: run-gd32stub

# The AT32F43x stub's portable parts with the same engine (stub/at32f43x/at32stub_board.c, docs/spec/stub-at32f43x.md)
AT32STUB_SRC := $(ROOT)/stub/common/stubeng.c $(ROOT)/stub/at32f43x/at32stub_board.c
AT32STUB_H   := $(ROOT)/stub/common/stubeng.h $(ROOT)/stub/at32f43x/at32stub.h $(ROOT)/stub/at32f43x/at32stub_header.h \
	$(ROOT)/stub/stm32f4/f4stub_header.h $(ROOT)/stub/gd32f30x/gd32stub_header.h
TESTS   += at32stubTest
at32stubTest: at32stubTest.c $(AT32STUB_SRC) $(AT32STUB_H)
	$(CC) $(CFLAGS) -Wshadow -I$(ROOT)/stub/common -I$(ROOT)/stub/at32f43x -I$(ROOT)/stub/stm32f4 -I$(ROOT)/stub/gd32f30x \
		-o $@ at32stubTest.c $(AT32STUB_SRC)

TESTS   += at32stubSim
at32stubSim: at32stubSim.c $(AT32STUB_SRC) $(AT32STUB_H)
	$(CC) $(CFLAGS) -Wshadow -I$(ROOT)/stub/common -I$(ROOT)/stub/at32f43x -o $@ at32stubSim.c $(AT32STUB_SRC)

run: run-at32stub
run-at32stub: at32stubTest at32stubSim
	./at32stubTest
	python3 f4stub_wire_check.py --at32 ./at32stubSim
.PHONY: run-at32stub

# FD6818 frames on a fake three-wire chip, ST7567 and ST7789 init streams and 2x scaling, key matrix decode with the
# column-to-ground side keys, the HR_C7000 DMR engine on plain register arrays, the Baofeng factory calibration decoder
# (modem-hrc7000.md)
HRC7    := $(ROOT)/drivers/modem/hrc7000
TESTS   += fd6818Test st7567Test st7735Test st7789Test keymatrixTest sharedPttTest plugPttTest hrc7000DmrTest baofengCalTest chswitchTest

fd6818Test: fd6818Test.c $(ROOT)/drivers/rf/fd6818/fd6818.c $(RFBUS) $(ROOT)/drivers/rf/fd6818/fd6818_setup_b.c $(ROOT)/drivers/rf/fd6818/fd6818.h $(SUBAUDIO)
	$(CC) $(CFLAGS) -Wshadow -o $@ fd6818Test.c $(ROOT)/drivers/rf/fd6818/fd6818.c $(RFBUS) $(ROOT)/drivers/rf/fd6818/fd6818_setup_b.c $(SUBAUDIO)

st7567Test: st7567Test.c $(ROOT)/drivers/display/st7567/st7567.c $(ROOT)/drivers/display/st7567/st7567.h
	$(CC) $(CFLAGS) -Wshadow -o $@ st7567Test.c $(ROOT)/drivers/display/st7567/st7567.c

st7735Test: st7735Test.c $(ROOT)/drivers/display/st7735/st7735.c $(ROOT)/drivers/display/st7735/st7735.h
	$(CC) $(CFLAGS) -Wshadow -o $@ st7735Test.c $(ROOT)/drivers/display/st7735/st7735.c

st7789Test: st7789Test.c $(ROOT)/drivers/display/st7789/st7789.c $(ROOT)/drivers/display/st7789/st7789.h
	$(CC) $(CFLAGS) -Wshadow -o $@ st7789Test.c $(ROOT)/drivers/display/st7789/st7789.c

# A channel switch's position from its code lines (drivers/input/chswitch)
chswitchTest: chswitchTest.c $(ROOT)/drivers/input/chswitch/chswitch.c $(ROOT)/drivers/input/chswitch/chswitch.h
	$(CC) $(CFLAGS) -I$(ROOT)/drivers -Wshadow -o $@ chswitchTest.c $(ROOT)/drivers/input/chswitch/chswitch.c

sharedPttTest: sharedPttTest.c $(ROOT)/drivers/input/sharedptt/shared_ptt.c $(ROOT)/drivers/input/sharedptt/shared_ptt.h $(ROOT)/drivers/input/plugptt/plug_ptt.c
	$(CC) $(CFLAGS) -Wshadow -o $@ sharedPttTest.c $(ROOT)/drivers/input/sharedptt/shared_ptt.c $(ROOT)/drivers/input/plugptt/plug_ptt.c
plugPttTest: plugPttTest.c $(ROOT)/drivers/input/plugptt/plug_ptt.c $(ROOT)/drivers/input/plugptt/plug_ptt.h
	$(CC) $(CFLAGS) -Wshadow -o $@ plugPttTest.c $(ROOT)/drivers/input/plugptt/plug_ptt.c
keymatrixTest: keymatrixTest.c $(ROOT)/drivers/input/keymatrix/keymatrix.c $(ROOT)/drivers/input/keymatrix/keymatrix.h
	$(CC) $(CFLAGS) -Wshadow -o $@ keymatrixTest.c $(ROOT)/drivers/input/keymatrix/keymatrix.c

# C7000 receive reports through the same call stack to the vocoder input.
TESTS += hrc7000RxChainTest
C7RXCHAIN = hrc7000RxChainTest.c $(HRC7)/hrc7000_dmr.c $(HRC7)/hrc7000_cach.c $(HRC7)/hrc7000.c $(CORE)/dmr/call/dmr_call.c $(RXSEEN) \
            $(CORE)/dmr/sfr.c $(CORE)/dmr/call/dmr_lc.c $(CORE)/dmr/fec/dmrFec.c $(CORE)/dmr/fec/dmrSoftComb.c $(CORE)/dmr/fec/dmrCach.c $(CORE)/dmr/ambe/ambeFec.c
hrc7000RxChainTest: $(C7RXCHAIN) $(wildcard $(HRC7)/*.h) $(wildcard $(CORE)/dmr/call/*.h) $(ROOT)/hal/hal_dmr_modem.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ $(C7RXCHAIN)
hrc7000DmrTest: hrc7000DmrTest.c $(HRC7)/hrc7000_dmr.c $(HRC7)/hrc7000_cach.c $(HRC7)/hrc7000.c $(HRC7)/hrc7000_dmr.h $(HRCDMR)/hrc_voice_seq.h $(HRC7)/hrc7000.h $(ROOT)/hal/hal_dmr_modem.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ hrc7000DmrTest.c $(HRC7)/hrc7000_dmr.c $(HRC7)/hrc7000_cach.c $(HRC7)/hrc7000.c $(CORE)/dmr/fec/dmrFec.c $(CORE)/dmr/fec/dmrSoftComb.c

# The HR_C7000 as an air interface provider and receive tap (drivers/modem/hrc7000/hrc7000_air.c) on a simulated
# chip (the soft modem is the test's own stand-in: airSoftmodemTest covers the real one)
TESTS   += hrc7000AirTest
hrc7000AirTest: hrc7000AirTest.c fuzz.h $(HRC7)/hrc7000_air.c $(HRC7)/hrc7000_air.h $(HRC7)/hrc7000_dmr.c $(HRC7)/hrc7000.c $(ROOT)/hal/hal_air.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_P25=1 -o $@ hrc7000AirTest.c $(HRC7)/hrc7000_air.c $(HRC7)/hrc7000_dmr.c $(HRC7)/hrc7000.c \
		$(CORE)/dmr/fec/dmrFec.c $(CORE)/dmr/fec/dmrSoftComb.c

# The HR_C7000 BS outbound (drivers/modem/hrc7000/hrc7000_bs.c, split duplex TX half), and the slot engine's suite again
# with its hooks built in
HRC7BS  := $(HRC7)/hrc7000_bs.c $(HRC7)/hrc7000_dmr.c $(HRC7)/hrc7000_cach.c $(HRC7)/hrc7000.c $(CORE)/dmr/fec/dmrFec.c $(CORE)/dmr/fec/dmrSoftComb.c
TESTS   += hrc7000BsTest hrc7000DmrTestSplit
hrc7000BsTest: hrc7000BsTest.c $(HRC7BS) $(wildcard $(HRC7)/*.h) $(ROOT)/hal/hal_dmr_modem.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_HOTSPOT_SPLIT=1 -o $@ hrc7000BsTest.c $(HRC7BS)

hrc7000DmrTestSplit: hrc7000DmrTest.c $(HRC7BS) $(wildcard $(HRC7)/*.h) $(ROOT)/hal/hal_dmr_modem.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_HOTSPOT_SPLIT=1 -o $@ hrc7000DmrTest.c $(HRC7BS)

# The RDA5807M broadcast receiver driver and the bit-banged I2C master, on a simulated chip (airband-and-broadcast.md 4)
TESTS   += rda5807mTest
RDA     := $(ROOT)/drivers/bcast/rda5807m
I2CG    := $(ROOT)/drivers/bus/i2c_gpio

rda5807mTest: rda5807mTest.c $(RDA)/rda5807m.c $(RDA)/rda5807m.h $(RDA)/rda5807m_hal.c $(RDA)/rda5807m_hal.h \
		$(I2CG)/i2c_gpio.c $(I2CG)/i2c_gpio.h $(ROOT)/hal/hal_bcast.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ rda5807mTest.c $(RDA)/rda5807m.c $(RDA)/rda5807m_hal.c $(I2CG)/i2c_gpio.c

# The KTMicro AM/FM receiver driver on a register file (airband-and-broadcast.md 2)
TESTS   += ktamfmTest
KTAMFM  := $(ROOT)/drivers/bcast/ktamfm
ktamfmTest: ktamfmTest.c $(KTAMFM)/ktamfm.c $(KTAMFM)/ktamfm.h
	$(CC) $(CFLAGS) -Wshadow -o $@ ktamfmTest.c $(KTAMFM)/ktamfm.c

# The LIS3DH accelerometer driver on a register model
TESTS   += lis3dhTest
lis3dhTest: lis3dhTest.c $(ROOT)/drivers/sensor/lis3dh/lis3dh.c $(ROOT)/drivers/sensor/lis3dh/lis3dh.h
	$(CC) $(CFLAGS) -Wshadow -o $@ lis3dhTest.c $(ROOT)/drivers/sensor/lis3dh/lis3dh.c

# The ILI9341-class panel driver: its init streams and windows (drivers/display/ili9341)
TESTS   += ili9341Test
ili9341Test: ili9341Test.c $(ROOT)/drivers/display/ili9341/ili9341.c $(ROOT)/drivers/display/ili9341/ili9341.h
	$(CC) $(CFLAGS) -Wshadow -o $@ ili9341Test.c $(ROOT)/drivers/display/ili9341/ili9341.c

baofengCalTest: baofengCalTest.c $(ROOT)/drivers/cal/baofeng/baofeng_cal.c $(ROOT)/drivers/cal/baofeng/baofeng_cal.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ baofengCalTest.c $(ROOT)/drivers/cal/baofeng/baofeng_cal.c

run: run-drivers
run-drivers: fd6818Test st7567Test st7735Test st7789Test keymatrixTest sharedPttTest chswitchTest plugPttTest hrc7000DmrTest hrc7000AirTest baofengCalTest rda5807mTest \
             lis3dhTest hrc7000BsTest hrc7000DmrTestSplit ktamfmTest ili9341Test
	./ili9341Test
	./hrc7000BsTest
	./ktamfmTest
	./hrc7000DmrTestSplit
	./lis3dhTest
	./rda5807mTest
	./fd6818Test
	./st7567Test
	./st7735Test
	./st7789Test
	./keymatrixTest
	./sharedPttTest
	./chswitchTest
	./plugPttTest
	./hrc7000DmrTest
	./hrc7000AirTest
	./baofengCalTest
	python3 -I $(ROOT)/tools/hrc7000_codec.py --self-test
.PHONY: run-drivers

# The BK4819 driver: main and LO chips on one shared three-wire bus (docs/spec/hardware-db25d.md 4)
TESTS   += bk4819Test

# The AT1141 LO (a superhet's local oscillator on the same bus kind): divider plan, PLL word, init and tune order
TESTS   += at1141Test

# The FD6818 in a superhet (main transceiver and LO, also the 0x7813 LO): words and write orders
TESTS   += fd6818shTest

# The superhet chip ops each of those drivers provides: filled in, and the same writes as the driver's own calls
TESTS   += superhetTest

# Superhet chip detection: every main / LO pair found and bound, parts not driven left alone, the sub-audio source
TESTS   += superhetChipsTest

# The RF register bus on a bit-banged I2C bus: frames, byte order, no acknowledge, the critical section
TESTS   += rfbusI2cTest

rfbusI2cTest: rfbusI2cTest.c $(ROOT)/drivers/rf/rfbus/rfbus_i2c.c $(RFBUS) $(ROOT)/drivers/rf/rfbus/rfbus_i2c.h
	$(CC) $(CFLAGS) -Wshadow -o $@ rfbusI2cTest.c $(ROOT)/drivers/rf/rfbus/rfbus_i2c.c $(RFBUS)

fd6818shTest: fd6818shTest.c $(ROOT)/drivers/rf/fd6818/fd6818sh.c $(RFBUS) $(ROOT)/drivers/rf/fd6818/fd6818sh.h $(SUBAUDIO)
	$(CC) $(CFLAGS) -Wshadow -o $@ fd6818shTest.c $(ROOT)/drivers/rf/fd6818/fd6818sh.c $(RFBUS) $(SUBAUDIO)

at1141Test: at1141Test.c $(ROOT)/drivers/rf/at1141/at1141.c $(RFBUS) $(ROOT)/drivers/rf/at1141/at1141.h
	$(CC) $(CFLAGS) -Wshadow -o $@ at1141Test.c $(ROOT)/drivers/rf/at1141/at1141.c $(RFBUS) -lm

SUPERHET_SRC := $(ROOT)/drivers/rf/bk4819/bk4819.c $(ROOT)/drivers/rf/bk4819/bk4819_superhet.c \
	$(ROOT)/drivers/rf/fd6818/fd6818sh.c $(ROOT)/drivers/rf/fd6818/fd6818sh_superhet.c \
	$(ROOT)/drivers/rf/at1141/at1141.c $(ROOT)/drivers/rf/at1141/at1141_superhet.c $(RFBUS) $(SUBAUDIO)
superhetTest: superhetTest.c $(SUPERHET_SRC) $(ROOT)/drivers/rf/superhet/superhet.h
	$(CC) $(CFLAGS) -Wshadow -o $@ superhetTest.c $(SUPERHET_SRC) -lm

superhetChipsTest: superhetChipsTest.c $(SUPERHET_SRC) $(ROOT)/drivers/rf/superhet/superhet_chips.c \
		$(ROOT)/drivers/rf/superhet/superhet_chips.h $(ROOT)/drivers/rf/superhet/superhet.h
	$(CC) $(CFLAGS) -Wshadow -o $@ superhetChipsTest.c $(ROOT)/drivers/rf/superhet/superhet_chips.c $(SUPERHET_SRC) -lm

bk4819Test: bk4819Test.c $(ROOT)/drivers/rf/bk4819/bk4819.c $(RFBUS) $(ROOT)/drivers/rf/bk4819/bk4819.h $(SUBAUDIO)
	$(CC) $(CFLAGS) -Wshadow -o $@ bk4819Test.c $(ROOT)/drivers/rf/bk4819/bk4819.c $(RFBUS) $(SUBAUDIO)

# The HR_C7000 clock arithmetic (platform/hrc7000/clock_math.h): the PLL words, UART divisor, bit-bang phase length
TESTS   += hrc7000ClockTest

hrc7000ClockTest: hrc7000ClockTest.c $(ROOT)/platform/hrc7000/clock_math.h
	$(CC) $(CFLAGS) -Wshadow -o $@ hrc7000ClockTest.c

# Its UART set-up (platform/hrc7000/uart_format.h) on a model UART that drops writes while busy (gotchas.md 2.8)
TESTS   += hrc7000UartFormatTest

hrc7000UartFormatTest: hrc7000UartFormatTest.c $(ROOT)/platform/hrc7000/uart_format.h
	$(CC) $(CFLAGS) -Wshadow -o $@ hrc7000UartFormatTest.c

# The host port's wait for a quiet line before a write (platform/hrc7000/uart_idle.h, gotchas.md 16.5)
TESTS   += hrc7000UartIdleTest

hrc7000UartIdleTest: hrc7000UartIdleTest.c $(ROOT)/platform/hrc7000/uart_idle.h
	$(CC) $(CFLAGS) -Wshadow -o $@ hrc7000UartIdleTest.c

# The host port's batching of a stream's characters before a host link pass (platform/hrc7000/uart_batch.h)
TESTS   += hrc7000UartBatchTest

hrc7000UartBatchTest: hrc7000UartBatchTest.c $(ROOT)/platform/hrc7000/uart_batch.h
	$(CC) $(CFLAGS) -Wshadow -o $@ hrc7000UartBatchTest.c

# The per-burst RF task's first-burst timing (platform/hrc7000/dmr_rfburst_timing.h)
TESTS   += hrc7000RfburstTest

hrc7000RfburstTest: hrc7000RfburstTest.c $(ROOT)/platform/hrc7000/dmr_rfburst_timing.h
	$(CC) $(CFLAGS) -Wshadow -o $@ hrc7000RfburstTest.c

# The GPIO interrupt watch's lost-interrupt test (platform/hrc7000/irq_stall.h)
TESTS   += hrc7000IrqStallTest

hrc7000IrqStallTest: hrc7000IrqStallTest.c $(ROOT)/platform/hrc7000/irq_stall.h
	$(CC) $(CFLAGS) -Wshadow -o $@ hrc7000IrqStallTest.c

# The 3-wire bit-banged bus (drivers/rf/rfbus): frames on a model chip, normal and fast timing, both address formats
TESTS   += rfbus3wTest

rfbus3wTest: rfbus3wTest.c $(RFBUS) $(ROOT)/drivers/rf/rfbus/rfbus.h
	$(CC) $(CFLAGS) -Wshadow -o $@ rfbus3wTest.c $(RFBUS)

# The GD32F30x clocks' fold (platform/gd32f30x/time_fold.h): 32-bit running counts against a 64-bit reference
TESTS   += gd32TimeFoldTest

gd32TimeFoldTest: gd32TimeFoldTest.c $(ROOT)/platform/gd32f30x/time_fold.h
	$(CC) $(CFLAGS) -Wshadow -o $@ gd32TimeFoldTest.c

# The HR_C7000 codec slot (platform/hrc7000/codec_slot.h): versions 1 and 2, the move, the refusals, and the slot
# tools/hrc7000_codec.py writes (docs/spec/codec-placement.md)
TESTS   += hrc7000CodecSlotTest

hrc7000CodecSlotTest: hrc7000CodecSlotTest.c $(ROOT)/platform/hrc7000/codec_slot.h
	$(CC) $(CFLAGS) -Wshadow -o $@ hrc7000CodecSlotTest.c

run: run-platform
run-platform: bk4819Test at1141Test fd6818shTest superhetTest superhetChipsTest rfbusI2cTest hrc7000ClockTest hrc7000UartFormatTest hrc7000CodecSlotTest \
		hrc7000IrqStallTest hrc7000UartIdleTest hrc7000UartBatchTest hrc7000RfburstTest gd32TimeFoldTest rfbus3wTest
	./bk4819Test
	./at1141Test
	./fd6818shTest
	./superhetTest
	./superhetChipsTest
	./rfbusI2cTest
	./hrc7000ClockTest
	./hrc7000UartFormatTest
	./hrc7000UartIdleTest
	./hrc7000UartBatchTest
	./hrc7000IrqStallTest
	./hrc7000RfburstTest
	./gd32TimeFoldTest
	./rfbus3wTest
	python3 -I $(ROOT)/tools/hrc7000_codec.py --test-slot hrc7000_test_slot.bin
	./hrc7000CodecSlotTest hrc7000_test_slot.bin
.PHONY: run-platform

# The HR_C7000 interrupt stack's fill, canary and high-water count (platform/hrc7000/irq_stack.h)
TESTS   += hrc7000IrqStackTest

hrc7000IrqStackTest: hrc7000IrqStackTest.c $(ROOT)/platform/hrc7000/irq_stack.h
	$(CC) $(CFLAGS) -Wshadow -o $@ hrc7000IrqStackTest.c

run: run-irqstack
run-irqstack: hrc7000IrqStackTest
	./hrc7000IrqStackTest
.PHONY: run-irqstack

# The host link's network personality: the IP gateway between a fake USB network interface and fake air ops (the
# radio's own services are mdnsTest's and tftpTest's)
HLNET   := hostlinkNetTest.c $(CORE)/hostlink/hostlink_net.c $(CORE)/hostlink/hostlink_net_air.c $(CORE)/dmr/ipGateway.c \
           $(CORE)/dmr/dmrAirQueue.c \
           $(CORE)/net/net.c $(CORE)/hostlink/hostlink_view.c $(CORE)/net/tcp.c $(CORE)/debuglink/dl_fmt.c $(DATA) $(FRAME)
HLNET_OFF := -DCONFIG_NET_KISS=0 -DCONFIG_NET_HTTP=0 -DCONFIG_NET_RIGCTL=0 -DCONFIG_NET_APRSIS=0 -DCONFIG_MDNS=0 -DCONFIG_TFTP=0 \
             -DCONFIG_NET_USRP=0
TESTS   += hostlinkNetTest

hostlinkNetTest: $(HLNET) $(CORE)/hostlink/hostlink_net.h $(CORE)/hostlink/hostlink_net_air.h $(CORE)/dmr/ipGateway.h $(ROOT)/hal/hal_netif.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow $(HLNET_OFF) -o $@ $(HLNET)

run: run-hlnet
run-hlnet: hostlinkNetTest
	./hostlinkNetTest
	python3 -I $(ROOT)/tools/bench/dmr_packet.py --self-test
.PHONY: run-hlnet

# PPP on the serial host link (core/net/ppp.c) and its glue to the real gateway (core/hostlink/hostlink_ppp.c), against
# a scripted peer, with a seeded fuzz loop (RFOUNDRY_FUZZ_ITERS); pppPeer runs the same on a pseudo-terminal for pppd
# (tools/rfoundry_ppp_interop.sh)
PPPT    := $(CORE)/net/ppp.c $(CORE)/hostlink/hostlink_ppp.c $(CORE)/dmr/ipGateway.c $(DATA)
TESTS   += pppTest

pppTest: pppTest.c fuzz.h $(PPPT) $(CORE)/net/ppp.h $(CORE)/hostlink/hostlink_ppp.h $(CORE)/dmr/ipGateway.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_NET_PPP=1 -o $@ pppTest.c $(PPPT)

PPPPEER := pppPeer.c $(PPPT) $(CORE)/net/tcp.c $(CORE)/debuglink/dl_frame.c $(CORE)/snmp/snmp.c \
           $(CORE)/snmp/snmpBer.c $(CORE)/snmp/snmpMib.c
TESTS   += pppPeer

pppPeer: $(PPPPEER) $(CORE)/net/ppp.h $(CORE)/net/tcp.h $(CORE)/hostlink/hostlink_ppp.h $(wildcard $(CORE)/snmp/*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_NET_PPP=1 -o $@ $(PPPPEER)

run: run-ppp
run-ppp: pppTest pppPeer
	./pppTest
.PHONY: run-ppp

# The radio's own services on the USB network link, behind the real gateway (core/net): the mDNS responder, and the
# TFTP server with codeplug.bin on a simulated flash. Their frames go to pcaps that tshark checks when it's there
MDNST   := mdnsTest.c $(CORE)/net/mdns.c $(CORE)/dmr/ipGateway.c $(DATA)
TFTPT   := tftpTest.c $(CORE)/net/tftp.c $(CORE)/net/tftp_codeplug.c $(CORE)/net/tftp_iddb.c $(CORE)/dmr/ipGateway.c $(DATA) \
           $(CORE)/codeplug/codeplug.c $(CORE)/codeplug/codeplug_kv.c $(CORE)/codeplug/codeplug_tag.c $(CORE)/codeplug/dmr_iddb.c $(CORE)/storage/storage.c \
           sim/sim_flash.c
TESTS   += mdnsTest tftpTest

mdnsTest: $(MDNST) $(CORE)/net/mdns.h $(CORE)/dmr/ipGateway.h
	$(CC) $(CFLAGS) -Wshadow -o $@ $(MDNST)

# (the fast codeplug protocol's share of the staging area is cpsFastTest's)
tftpTest: $(TFTPT) $(CORE)/net/tftp.h $(CORE)/net/tftp_codeplug.h $(CORE)/net/tftp_iddb.h $(CORE)/codeplug/dmr_iddb.h $(CORE)/dmr/ipGateway.h $(ROOT)/hal/hal_flash.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DCONFIG_CPS_FAST=0 -o $@ $(TFTPT)

run: run-net
run-net: mdnsTest tftpTest
	./mdnsTest
	./tftpTest
ifneq ($(TSHARK),)
	@"$(TSHARK)" -r mdnsTest.pcap -o ip.check_checksum:TRUE -o udp.check_checksum:TRUE -z expert,note -q > netTest.expert
	@"$(TSHARK)" -r tftpTest.pcap -o ip.check_checksum:TRUE -o udp.check_checksum:TRUE -z expert,note -q >> netTest.expert
	@# the TFTP ERROR packets and the gateway's ICMP port unreachables the tests ask for are expected; anything else
	@# malformed or bad is not
	@if grep -i -E "malformed|bad|incorrect|error" netTest.expert | grep -v -E "TFTP ERROR packet|ICMP +Type indicates an error|^Errors" | grep -q .; then \
		echo "# tshark found problems"; cat netTest.expert; exit 1; else echo "# tshark: mDNS and TFTP frames well formed"; fi
endif
.PHONY: run-net

# The sector journal and the settings store on a simulated NOR flash, with power cuts at every point of a write
STORE   := $(CORE)/storage/storage.c $(CORE)/settings/settings.c sim/sim_flash.c
TESTS   += settingsTest settingsPowerBytesTest

settingsTest: settingsTest.c $(STORE) $(wildcard $(CORE)/storage/*.h $(CORE)/settings/*.h sim/sim_flash.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DCONFIG_RADIO_DETOUR=1 -o $@ settingsTest.c $(STORE)

TESTS   += settingsPaLevelTest
settingsPaLevelTest: settingsTest.c $(STORE) $(wildcard $(CORE)/storage/*.h $(CORE)/settings/*.h sim/sim_flash.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DCONFIG_RADIO_DETOUR=1 -DCONFIG_PA_LEVEL_GUIDE=1 -o $@ settingsTest.c $(STORE)

# Check a board with power_bytes (board.h) and a build with Mic input auto enabled.
settingsPowerBytesTest: settingsTest.c $(STORE) $(wildcard $(CORE)/storage/*.h $(CORE)/settings/*.h sim/sim_flash.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DCONFIG_RADIO_DETOUR=1 -DCONFIG_TX_MIC_LIMITER=1 -DCONFIG_MIC_AUTO=1 -DPOWER_BYTES -o $@ settingsTest.c $(STORE)

# Crucible's audio defaults after a firmware change, through settings_init: the switch on, a fixed commit
TESTS   += settingsFwTest
settingsFwTest: settingsFwTest.c $(STORE) $(wildcard $(CORE)/storage/*.h $(CORE)/settings/*.h sim/sim_flash.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -DCONFIG_AUDIO_AGC_ON_UPDATE=1 -DRFOUNDRY_GIT_ID=0x12abcdefu -DCONFIG_YSF=1 -DCONFIG_YSF_POSITION=1 -o $@ settingsFwTest.c $(STORE)

# The same without the audio defaults: what every firmware change does
TESTS   += settingsFwPosTest
settingsFwPosTest: settingsFwTest.c $(STORE) $(wildcard $(CORE)/storage/*.h $(CORE)/settings/*.h sim/sim_flash.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -DCONFIG_AUDIO_AGC_ON_UPDATE=0 -DRFOUNDRY_GIT_ID=0x12abcdefu -DCONFIG_YSF=1 -DCONFIG_YSF_POSITION=1 -o $@ settingsFwTest.c $(STORE)

run: run-settings
run-settings: settingsTest settingsPaLevelTest settingsPowerBytesTest settingsFwTest settingsFwPosTest digitalAgcTest spiNorTest spiNandTest spiNandLutTest nandSectorsTest nandBlocksTest
	./settingsTest
	./settingsPaLevelTest
	./settingsPowerBytesTest
	./settingsFwTest
	./settingsFwPosTest
	./digitalAgcTest
	./spiNorTest
	./spiNandTest
	./spiNandLutTest
	./nandSectorsTest
	./nandBlocksTest
.PHONY: run-settings

# The UTC clock: calendar arithmetic, counting across the tick wrap, sources, RTC writes (core/clock)
TESTS   += clockTest
clockTest: clockTest.c $(CORE)/clock/clock.c $(CORE)/clock/utc.c $(wildcard $(CORE)/clock/*.h)
	$(CC) $(CFLAGS) -DCONFIG_CLOCK=1 -DCONFIG_SATELLITE_TLE=1 -DCONFIG_DEBUGLINK=1 -DCONFIG_POSITION=1 -I$(ROOT)/hal -I. -Wshadow -o $@ clockTest.c $(CORE)/clock/clock.c $(CORE)/clock/utc.c

TESTS   += satelliteStoreTest
SAT_STORE := $(CORE)/debuglink/debuglink_satellite.c $(CORE)/satellite/store.c $(CORE)/satellite/orbit.c \
	$(CORE)/satellite/frequency.c $(CORE)/storage/storage.c sim/sim_flash.c
TESTS   += satelliteChannelsTest
TESTS   += satelliteOrbitTest
TESTS   += satelliteServiceTest
SAT_ORBIT := $(CORE)/satellite/orbit.c $(CORE)/satellite/pass.c $(CORE)/satellite/doppler.c \
	$(CORE)/satellite/tracking.c $(CORE)/clock/utc.c
SAT_SERVICE := $(CORE)/satellite/service.c $(SAT_ORBIT)

satelliteStoreTest: satelliteStoreTest.c $(SAT_STORE) \
		$(wildcard $(CORE)/debuglink/*.h $(CORE)/satellite/*.h $(CORE)/storage/*.h) sim/sim_flash.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DCONFIG_SATELLITE_TLE=1 -DCONFIG_POSITION=1 -DCONFIG_CLOCK=1 \
		-o $@ satelliteStoreTest.c $(SAT_STORE) $(CORE)/clock/clock.c $(CORE)/clock/utc.c

run: run-satellite
run-satellite: clockTest satelliteStoreTest satelliteChannelsTest satelliteOrbitTest satelliteServiceTest
	./clockTest
	./satelliteStoreTest
	./satelliteChannelsTest
	./satelliteOrbitTest
	./satelliteServiceTest
.PHONY: run-satellite

satelliteChannelsTest: satelliteChannelsTest.c $(CORE)/satellite/channels.c $(CORE)/satellite/frequency.c \
		$(wildcard $(CORE)/satellite/*.h $(CORE)/codeplug/*.h $(CORE)/radio/*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -o $@ satelliteChannelsTest.c $(CORE)/satellite/channels.c $(CORE)/satellite/frequency.c

satelliteOrbitTest: satelliteOrbitTest.c $(SAT_ORBIT) $(wildcard $(CORE)/satellite/*.h)
	$(CC) $(CFLAGS) -DCONFIG_POSITION=0 -I$(ROOT)/hal -I. -Wshadow -o $@ satelliteOrbitTest.c $(SAT_ORBIT) -lm

satelliteServiceTest: satelliteServiceTest.c $(SAT_SERVICE) $(wildcard $(CORE)/satellite/*.h $(ROOT)/core/position/*.h)
	$(CC) $(CFLAGS) -DCONFIG_SATELLITE_TLE=1 -DCONFIG_POSITION=1 -I$(ROOT)/hal -I. -Wshadow \
		-o $@ satelliteServiceTest.c $(SAT_SERVICE)

# The SPI NOR driver against a model of the chip at the bus, and the journal and settings store on it (16 MB and
# 1 MB parts, power cuts tearing page programs and erases)
TESTS   += spiNorTest

spiNorTest: spiNorTest.c $(ROOT)/drivers/flash/spi_nor/spi_nor.c $(ROOT)/drivers/flash/spi_nor/spi_nor.h \
            $(ROOT)/drivers/bus/spi_bus.h $(STORE) $(wildcard $(CORE)/storage/*.h $(CORE)/settings/*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -o $@ spiNorTest.c $(ROOT)/drivers/flash/spi_nor/spi_nor.c \
		$(CORE)/storage/storage.c $(CORE)/settings/settings.c

# The SPI NAND driver against a model of the chip at the bus: ID, page reads through the cache, ECC status, bad-block
# marks, a chip that stays busy or doesn't answer; program loads, internal data moves, erase, the block lock, the write
# window, reported failures
TESTS   += spiNandTest

spiNandTest: spiNandTest.c $(ROOT)/drivers/flash/spi_nand/spi_nand.c $(ROOT)/drivers/flash/spi_nand/spi_nand.h \
             $(ROOT)/drivers/bus/spi_bus.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ spiNandTest.c $(ROOT)/drivers/flash/spi_nand/spi_nand.c

# APRS AFSK through an RF chip's tone generator: one tone write per change, the timer at the baud rate, refusals
TESTS   += afskTonegenTest

afskTonegenTest: afskTonegenTest.c $(ROOT)/drivers/audio/afsk_tonegen/afsk_tonegen.c \
                 $(ROOT)/drivers/audio/afsk_tonegen/afsk_tonegen.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ afskTonegenTest.c $(ROOT)/drivers/audio/afsk_tonegen/afsk_tonegen.c

# The factory block map over an SPI NAND: the shift block 0 gives, bad blocks, the reserved pool, no table
TESTS   += spiNandLutTest

spiNandLutTest: spiNandLutTest.c $(ROOT)/drivers/flash/spi_nand/spi_nand_lut.c $(ROOT)/drivers/flash/spi_nand/spi_nand_lut.h
	$(CC) $(CFLAGS) -Wshadow -o $@ spiNandLutTest.c $(ROOT)/drivers/flash/spi_nand/spi_nand_lut.c

# NOR-like 4 KB sectors over NAND (drivers/flash/nand_sectors) on a simulated NAND: bad and worn blocks, garbage
# collection, wear leveling, a power cut at every operation of a write, an erase and a garbage collection (torn pages
# of several kinds), then core/storage and core/settings on top across reboots and cuts
# and the open-firmware CPS writing a whole codeplug through the DB25-D's sector replace, with cuts
NSECT   := $(ROOT)/drivers/flash/nand_sectors/nand_sectors.c $(CORE)/storage/storage.c $(CORE)/settings/settings.c \
           $(CORE)/cps/cps_openfw.c $(CORE)/codeplug/codeplug.c $(CORE)/codeplug/codeplug_kv.c $(CORE)/codeplug/codeplug_tag.c
TESTS   += nandSectorsTest

nandSectorsTest: nandSectorsTest.c $(NSECT) $(ROOT)/drivers/flash/nand_sectors/nand_sectors.h \
                 $(wildcard $(CORE)/storage/*.h $(CORE)/settings/*.h $(CORE)/cps/*.h $(CORE)/codeplug/*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ nandSectorsTest.c $(NSECT)

# The block-mapped NAND device (drivers/flash/nand_blocks) on the same simulated NAND: copies in address order, NOR
# writes, bad and worn blocks, foreign data, a power cut at every operation of a script (torn pages of several kinds)
NBLK    := $(ROOT)/drivers/flash/nand_blocks/nand_blocks.c
TESTS   += nandBlocksTest

nandBlocksTest: nandBlocksTest.c $(NBLK) $(ROOT)/drivers/flash/nand_blocks/nand_blocks.h \
                $(ROOT)/drivers/flash/nand_sectors/nand_sectors.h
	$(CC) $(CFLAGS) -Wshadow -o $@ nandBlocksTest.c $(NBLK) $(ROOT)/drivers/flash/nand_sectors/nand_sectors.c

# Codeplug editing: the open-firmware record encoder, the built-in set made a stored codeplug, zones / contacts / lists,
# the round trip read -> write -> read, power cuts during an edit
CPEDIT  := $(CORE)/codeplug/codeplug.c $(CORE)/codeplug/codeplug_kv.c $(CORE)/codeplug/codeplug_tag.c $(CORE)/storage/storage.c sim/sim_flash.c
TESTS   += codeplugEditTest

codeplugEditTest: codeplugEditTest.c $(CPEDIT) $(wildcard $(CORE)/codeplug/*.h $(CORE)/storage/*.h sim/sim_flash.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -o $@ codeplugEditTest.c $(CPEDIT)

# The channels' power bytes after the board's level count changed (codeplug_power_migrate)
TESTS   += codeplugPowerMigrateTest

codeplugPowerMigrateTest: codeplugPowerMigrateTest.c $(CPEDIT) $(wildcard $(CORE)/codeplug/*.h $(CORE)/storage/*.h sim/sim_flash.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -o $@ codeplugPowerMigrateTest.c $(CPEDIT)

# The same board with its own byte table (board_t.power_bytes): never migrated
TESTS   += codeplugPowerMigrateTestBytes

codeplugPowerMigrateTestBytes: codeplugPowerMigrateTest.c $(CPEDIT) $(wildcard $(CORE)/codeplug/*.h $(CORE)/storage/*.h sim/sim_flash.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DPOWER_BYTES -o $@ codeplugPowerMigrateTest.c $(CPEDIT)

run: run-cpedit
run-cpedit: codeplugEditTest codeplugPowerMigrateTest codeplugPowerMigrateTestBytes
	./codeplugEditTest
	./codeplugPowerMigrateTest
	./codeplugPowerMigrateTestBytes
.PHONY: run-cpedit

# The codeplug settings area: keyed values, unknown keys kept, invalid and newer areas, power cuts during a write
TESTS   += codeplugKvTest

codeplugKvTest: codeplugKvTest.c $(CPEDIT) $(wildcard $(CORE)/codeplug/*.h $(CORE)/storage/*.h sim/sim_flash.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -o $@ codeplugKvTest.c $(CPEDIT)

run: run-cpkv
run-cpkv: codeplugKvTest
	./codeplugKvTest
.PHONY: run-cpkv

# The generic channel-mode layer (core/codeplug/codeplug_tag.c, codeplug_records.c) with a synthetic kind: tags, the
# live rule, writes that rename, make plain or meet a stale tag, unknown kinds, a full area, the mode record families
TESTS   += codeplugTagTest
CPTAG   := $(CORE)/codeplug/codeplug.c $(CORE)/codeplug/codeplug_kv.c $(CORE)/storage/storage.c sim/sim_flash.c

codeplugTagTest: codeplugTagTest.c $(CPTAG) $(CORE)/codeplug/codeplug_tag.c $(CORE)/codeplug/codeplug_records.c \
                 $(wildcard $(CORE)/codeplug/*.h $(CORE)/storage/*.h sim/sim_flash.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -o $@ codeplugTagTest.c $(CPTAG)

run: run-cptag
run-cptag: codeplugTagTest
	./codeplugTagTest
.PHONY: run-cptag

# P25 in the codeplug (core/p25/p25_codeplug.c): the shared vectors, conventional and trunked set-ups; built with the
# trunked part off as well
TESTS   += p25CodeplugTest p25CodeplugConvTest
P25CP   := $(CPTAG) $(CORE)/codeplug/codeplug_talk.c $(CORE)/codeplug/codeplug_tag.c $(CORE)/codeplug/codeplug_records.c $(CORE)/p25/p25_codeplug.c

p25CodeplugTest: p25CodeplugTest.c $(P25CP) $(wildcard $(CORE)/codeplug/*.h $(CORE)/p25/*.h) ../vectors/channel-modes.txt
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DCONFIG_AIR=1 -DCONFIG_P25=1 -DCONFIG_P25_TRUNK=1 -o $@ p25CodeplugTest.c $(P25CP)

p25CodeplugConvTest: p25CodeplugTest.c $(P25CP) $(wildcard $(CORE)/codeplug/*.h $(CORE)/p25/*.h) ../vectors/channel-modes.txt
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DCONFIG_AIR=1 -DCONFIG_P25=1 -DCONFIG_P25_TRUNK=0 -o $@ p25CodeplugTest.c $(P25CP)

run: run-p25cp
run-p25cp: p25CodeplugTest p25CodeplugConvTest
	./p25CodeplugTest
	./p25CodeplugConvTest
.PHONY: run-p25cp

# NXDN in the codeplug (core/nxdn/nxdn_codeplug.c): the shared vectors, a channel's set-up, a channel saved from the radio
TESTS   += nxdnCodeplugTest
NXDNCP  := $(CPTAG) $(CORE)/codeplug/codeplug_talk.c $(CORE)/codeplug/codeplug_tag.c $(CORE)/codeplug/codeplug_records.c $(CORE)/nxdn/nxdn_codeplug.c

nxdnCodeplugTest: nxdnCodeplugTest.c $(NXDNCP) $(wildcard $(CORE)/codeplug/*.h $(CORE)/nxdn/*.h) ../vectors/channel-modes.txt
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DCONFIG_AIR=1 -DCONFIG_NXDN=1 -DCONFIG_NXDN_SCRAMBLER=1 -o $@ nxdnCodeplugTest.c $(NXDNCP)

run: run-nxdncp
run-nxdncp: nxdnCodeplugTest
	./nxdnCodeplugTest
.PHONY: run-nxdncp

TESTS   += ysfCodeplugTest
YSFCP   := $(CPTAG) $(CORE)/codeplug/codeplug_talk.c $(CORE)/codeplug/codeplug_tag.c $(CORE)/codeplug/codeplug_records.c $(CORE)/ysf/ysf_codeplug.c

ysfCodeplugTest: ysfCodeplugTest.c $(YSFCP) $(wildcard $(CORE)/codeplug/*.h $(CORE)/ysf/*.h) ../vectors/channel-modes.txt
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DCONFIG_AIR=1 -DCONFIG_YSF=1 -o $@ ysfCodeplugTest.c $(YSFCP)

run: run-ysfcp
run-ysfcp: ysfCodeplugTest
	./ysfCodeplugTest
.PHONY: run-ysfcp

TESTS   += m17CodeplugTest
M17CP   := $(CPTAG) $(CORE)/codeplug/codeplug_talk.c $(CORE)/codeplug/codeplug_tag.c $(CORE)/codeplug/codeplug_records.c $(CORE)/m17/m17_codeplug.c $(CORE)/m17/m17_addr.c

m17CodeplugTest: m17CodeplugTest.c $(M17CP) $(wildcard $(CORE)/codeplug/*.h $(CORE)/m17/*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DCONFIG_AIR=1 -DCONFIG_M17=1 -o $@ m17CodeplugTest.c $(M17CP)

run: run-m17cp
run-m17cp: m17CodeplugTest
	./m17CodeplugTest
.PHONY: run-m17cp

TESTS   += dstarCodeplugTest
DSTARCP := $(CPTAG) $(CORE)/codeplug/codeplug_talk.c $(CORE)/codeplug/codeplug_tag.c $(CORE)/codeplug/codeplug_records.c $(CORE)/dstar/dstar_codeplug.c

dstarCodeplugTest: dstarCodeplugTest.c $(DSTARCP) $(wildcard $(CORE)/codeplug/*.h $(CORE)/dstar/*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DCONFIG_AIR=1 -DCONFIG_P25=1 -DCONFIG_MBE2400=1 -DCONFIG_DSTAR=1 -o $@ dstarCodeplugTest.c $(DSTARCP)

run: run-dstarcp
run-dstarcp: dstarCodeplugTest
	./dstarCodeplugTest
.PHONY: run-dstarcp

# Zone editing (core/codeplug/zone_edit.c) on the real codeplug over a simulated flash: add, move, remove, copy,
# rename, delete, a new channel added in one step, the limits
ZEDIT   := $(CORE)/codeplug/zone_edit.c $(CORE)/codeplug/zone_shift.c $(CORE)/codeplug/zone_settle.c $(CPEDIT) \
           $(CORE)/settings/settings.c
TESTS   += zoneEditTest

zoneEditTest: zoneEditTest.c $(ZEDIT) $(wildcard $(CORE)/codeplug/*.h $(CORE)/storage/*.h sim/sim_flash.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DCONFIG_RADIO_DETOUR=1 -o $@ zoneEditTest.c $(ZEDIT)

run: run-zedit
run-zedit: zoneEditTest
	./zoneEditTest
.PHONY: run-zedit

# Zone sharing's codeplug side: import (band limits, receive only, contacts by ID, update, undo; new zones through the
# zone write layer) and export
ZIMPORT := $(CORE)/codeplug/zone_import.c $(CORE)/codeplug/codeplug_talk.c $(CORE)/dmr/zoneShare.c $(ZEDIT)
TESTS   += zoneImportTest

# (without a mode that has systems: no modes part)
zoneImportTest: zoneImportTest.c $(ZIMPORT) $(CORE)/codeplug/zone_import.h $(CORE)/dmr/zoneShare.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DCONFIG_DMR_TRUNK=0 -o $@ zoneImportTest.c $(ZIMPORT)
# The same with the modes part: channels of a kind and their systems sent and taken (CONFIG_ZONE_SHARE_MODES)
TESTS   += zoneImportModesTest
zoneImportModesTest: zoneImportTest.c $(ZIMPORT) $(CORE)/codeplug/codeplug_records.c $(CORE)/codeplug/zone_import.h $(CORE)/dmr/zoneShare.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DCONFIG_AIR=1 -DCONFIG_P25=1 -o $@ zoneImportTest.c $(ZIMPORT) $(CORE)/codeplug/codeplug_records.c

# The modes part with NXDN alone on (CONFIG_ZONE_SHARE_MODES follows either mode)
TESTS   += zoneImportNxdnTest
zoneImportNxdnTest: zoneImportTest.c $(ZIMPORT) $(CORE)/codeplug/codeplug_records.c $(CORE)/codeplug/zone_import.h $(CORE)/dmr/zoneShare.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DCONFIG_AIR=1 -DCONFIG_NXDN=1 -o $@ zoneImportTest.c $(ZIMPORT) $(CORE)/codeplug/codeplug_records.c

run: run-zimport
run-zimport: zoneImportTest zoneImportModesTest zoneImportNxdnTest
	./zoneImportTest
	./zoneImportModesTest
	./zoneImportNxdnTest
.PHONY: run-zimport

# The open-firmware CPS shim against a simulated flash, driven like qdmr's UV380 driver (core/cps)
CPS     := $(CORE)/cps/cps_openfw.c $(CORE)/codeplug/codeplug.c $(CORE)/codeplug/codeplug_kv.c $(CORE)/codeplug/codeplug_tag.c $(CORE)/settings/settings.c \
           $(CORE)/storage/storage.c sim/sim_flash.c
TESTS   += cpsTest

cpsTest: cpsTest.c $(CPS) $(CORE)/input/keyassign.c $(CORE)/input/keyassign.h $(wildcard $(CORE)/cps/*.h $(CORE)/codeplug/*.h $(CORE)/settings/*.h $(CORE)/storage/*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DRFOUNDRY_GIT_STAMP='"20261125093007"' -DCONFIG_YSF=1 \
		-o $@ cpsTest.c $(CPS) $(CORE)/input/keyassign.c

run: run-cps
run-cps: cpsTest
	./cpsTest
.PHONY: run-cps

# The fast codeplug protocol (core/cps/cps_fast.c, docs/spec/cps-fast.md): LZ4 both ways, blank blocks, CRC compare,
# range refusals, direct and staged writes, power cuts all through a commit, the staging area shared with TFTP
CPSF    := $(CORE)/cps/cps_fast.c $(CORE)/cps/cps_lz4.c
TESTS   += cpsFastTest

cpsFastTest: cpsFastTest.c $(CPS) $(CPSF) $(CORE)/net/tftp_codeplug.c $(wildcard $(CORE)/cps/*.h $(CORE)/net/tftp*.h $(CORE)/storage/*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DCONFIG_TFTP_IDDB=0 -o $@ cpsFastTest.c $(CPS) $(CPSF) $(CORE)/net/tftp_codeplug.c

run: run-cpsfast
run-cpsfast: cpsFastTest cpsFastTestVoice
	./cpsFastTest
	./cpsFastTestVoice

# The same with voice prompts: the voice area (area 1, voice-prompts.md 7.1)
TESTS   += cpsFastTestVoice
cpsFastTestVoice: cpsFastTest.c $(CPS) $(CPSF) $(CORE)/net/tftp_codeplug.c $(CORE)/voice/voice_area.c $(wildcard $(CORE)/cps/*.h $(CORE)/net/tftp*.h $(CORE)/storage/*.h $(CORE)/voice/voice_area.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DCONFIG_TFTP_IDDB=0 -DCONFIG_VOICE_PROMPTS=1 -o $@ cpsFastTest.c $(CPS) $(CPSF) $(CORE)/net/tftp_codeplug.c $(CORE)/voice/voice_area.c
.PHONY: run-cpsfast

# tools/cps_client.py against the shim on stdin / stdout (cpsSim), when python3 is there; the sim also answers the
# debug link's VERSION, CODEPLUG and IDDB, for tools/cps_fast.py (cpsFastClientTest.py)
PYTHON  ?= $(shell command -v python3)
TESTS   += cpsSim
SIMDL   := $(CPSF) $(CORE)/debuglink/dl_frame.c $(CORE)/debuglink/debuglink_iddb.c $(CORE)/debuglink/dl_fmt.c \
	   $(CORE)/debuglink/debuglink_view_power.c $(CORE)/ysf/ysf_codeplug.c $(CORE)/codeplug/codeplug_records.c \
	   $(CORE)/codeplug/codeplug_talk.c $(CORE)/p25/p25_codeplug.c $(CORE)/nxdn/nxdn_codeplug.c $(CORE)/m17/m17_codeplug.c \
	   $(CORE)/m17/m17_addr.c $(CORE)/dstar/dstar_codeplug.c $(CORE)/voice/voice_area.c
# --detail prints each mode's channels as the radio reads them (the codeplug regression check's dump)
SIMYSF  := -DCONFIG_AIR=1 -DCONFIG_YSF=1 -DCONFIG_P25=1 -DCONFIG_P25_TRUNK=1 -DCONFIG_NXDN=1 -DCONFIG_M17=1 \
           -DCONFIG_MBE2400=1 -DCONFIG_DSTAR=1

cpsSim: cpsSim.c $(CPS) $(SIMDL) $(CORE)/codeplug/dmr_iddb.c $(wildcard $(CORE)/cps/*.h $(CORE)/codeplug/*.h $(CORE)/settings/*.h $(CORE)/storage/*.h $(CORE)/ysf/*.h $(CORE)/m17/*.h $(CORE)/dstar/*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DCONFIG_TFTP=0 $(SIMYSF) -DCONFIG_VOICE_PROMPTS=1 -o $@ cpsSim.c $(CPS) $(SIMDL) $(CORE)/codeplug/dmr_iddb.c

# The codeplug regression check's dump (site/tests/cpcheck.test.mjs) under the address and undefined-behavior
# sanitizers: cpsSim-san with every mode, cpsSim-no-<SWITCH> with that CONFIG_ switch off (site/tests/fixtures.py
# builds one for each switch crucible.toml's CI matrix or config/crucible.mk turns off that gates a channel kind). A
# switch off takes the ones named after it along (P25_TRUNK with P25), as config.h requires
CPDUMP_SAN := -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
CPDUMP_SRC := cpsSim.c $(CPS) $(SIMDL) $(CORE)/codeplug/dmr_iddb.c

cpsSim-san: $(CPDUMP_SRC) $(wildcard $(CORE)/codeplug/*.h $(CORE)/p25/*.h $(CORE)/nxdn/*.h $(CORE)/m17/*.h $(CORE)/dstar/*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DCONFIG_TFTP=0 $(SIMYSF) $(CPDUMP_SAN) -o $@ $(CPDUMP_SRC)

# D-STAR plays its voice through P25's path, so P25 off takes it along too
CPDUMP_DEPS = $(if $(filter P25,$*),DSTAR)
cpsSim-no-%: $(CPDUMP_SRC) $(wildcard $(CORE)/codeplug/*.h $(CORE)/p25/*.h $(CORE)/nxdn/*.h $(CORE)/m17/*.h $(CORE)/dstar/*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DCONFIG_TFTP=0 \
		$(filter-out -DCONFIG_$*% $(CPDUMP_DEPS:%=-DCONFIG_%%),$(SIMYSF)) -DCONFIG_$*=0 $(CPDUMP_DEPS:%=-DCONFIG_%=0) \
		$(CPDUMP_SAN) -o $@ $(CPDUMP_SRC)

# cpsSim as one real radio (site/tests/fixtures.py): SIM_RADIO_H its generated header (name, flash map, power levels,
# features), SIM_DEFS the board's codeplug base defines (board.mk MCU_DEFS), SIM_OUT the program
sim-radio: cpsSim.c $(CPS) $(SIMDL) $(CORE)/codeplug/dmr_iddb.c $(SIM_RADIO_H)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -DCONFIG_TFTP=0 $(SIMYSF) -DSIM_RADIO_H='"$(SIM_RADIO_H)"' $(SIM_DEFS) -o $(SIM_OUT) \
		cpsSim.c $(CPS) $(SIMDL) $(CORE)/codeplug/dmr_iddb.c
.PHONY: sim-radio

run: run-cpsclient
run-cpsclient: cpsSim
ifneq ($(PYTHON),)
	$(PYTHON) -B cpsClientTest.py
	$(PYTHON) -B cpsFastClientTest.py
	$(PYTHON) -B iddbLookupClientTest.py
	$(PYTHON) -B nxdnIddbReadTest.py
else
	@echo "# cpsClientTest, cpsFastClientTest, iddbLookupClientTest, nxdnIddbReadTest skipped (no python3)"
endif
.PHONY: run-cpsclient

# DMR Tier III PDUs, system identity and channel plans (core/dmr/trunk): the shared vectors, then the rules
T3PDU   := $(CORE)/dmr/trunk/t3_pdu.c $(CORE)/dmr/trunk/t3_sys.c $(CORE)/dmr/trunk/t3_plan.c $(CORE)/dmr/call/dmr_lc.c \
           $(CORE)/dmr/fec/dmrCach.c $(CORE)/dmr/fec/dmrFec.c $(CORE)/dmr/fec/dmrSoftComb.c $(RXSEEN)
TESTS   += t3PduTest

t3PduTest: t3PduTest.c $(T3PDU) $(wildcard $(CORE)/dmr/trunk/*.h) data/t3_vectors.jsonl
	$(CC) $(CFLAGS) -o $@ t3PduTest.c $(T3PDU)

run: run-t3pdu
run-t3pdu: t3PduTest
	./t3PduTest
.PHONY: run-t3pdu
TESTS   += t3MsTest
# Tier III systems from the codeplug (core/radio/radio_trunk_cp.c) and DL_CMD_CPKV, on a simulated flash
T3CP    := t3CodeplugTest.c $(CORE)/radio/radio_trunk.c $(CORE)/radio/radio_trunk_cp.c $(CORE)/codeplug/codeplug_records.c \
	   $(CORE)/debuglink/debuglink_cpkv.c $(CPEDIT)
TESTS   += t3CodeplugTest

t3CodeplugTest: $(T3CP) $(wildcard $(CORE)/codeplug/*.h $(CORE)/radio/radio_trunk.h $(CORE)/debuglink/*.h sim/sim_flash.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -I. -Wshadow -o $@ $(T3CP)
run: run-t3cp
run-t3cp: t3CodeplugTest
	./t3CodeplugTest
.PHONY: run-t3cp

t3MsTest: t3MsTest.c $(T3PDU) $(CORE)/dmr/trunk/t3_ms.c $(wildcard $(CORE)/dmr/trunk/*.h)
	$(CC) $(CFLAGS) -o $@ t3MsTest.c $(T3PDU) $(CORE)/dmr/trunk/t3_ms.c
run: run-t3ms
run-t3ms: t3MsTest
	./t3MsTest
.PHONY: run-t3ms
TESTS   += t3AccessTest
t3AccessTest: t3AccessTest.c $(T3PDU) $(CORE)/dmr/trunk/t3_ms.c $(wildcard $(CORE)/dmr/trunk/*.h)
	$(CC) $(CFLAGS) -o $@ t3AccessTest.c $(T3PDU) $(CORE)/dmr/trunk/t3_ms.c
run: run-t3access
run-t3access: t3AccessTest
	./t3AccessTest
.PHONY: run-t3access
# The engine with the radio's receive chain (CACH, short LC, slot type, BPTC) on raw control channel bursts
TESTS   += t3SiteTest
t3SiteTest: t3SiteTest.c $(T3PDU) $(CORE)/dmr/trunk/t3_ms.c $(wildcard $(CORE)/dmr/trunk/*.h) data/t3_site_tscc.jsonl
	$(CC) $(CFLAGS) -o $@ t3SiteTest.c $(T3PDU) $(CORE)/dmr/trunk/t3_ms.c
run: run-t3site
run-t3site: t3SiteTest
	./t3SiteTest
.PHONY: run-t3site
# The same engine on off-air recordings (not in the repository): skips unless RFOUNDRY_T3_RECORDINGS names a manifest,
# so CI never runs it; the skip prints a "# t3ReplayTest skipped" line
TESTS   += t3ReplayTest
t3ReplayTest: t3ReplayTest.c $(T3PDU) $(CORE)/dmr/trunk/t3_ms.c $(wildcard $(CORE)/dmr/trunk/*.h)
	$(CC) $(CFLAGS) -o $@ t3ReplayTest.c $(T3PDU) $(CORE)/dmr/trunk/t3_ms.c
run: run-t3replay
run-t3replay: t3ReplayTest
	./t3ReplayTest
.PHONY: run-t3replay

# USB / network audio building blocks (docs/spec/usb-audio.md): USRP framing, G.711 mu-law, the link's PTT watchdogs,
# the PCM jitter buffer between drifting clocks (core/usbaudio, not in the firmware yet)
UAUDIO  := usrpTest.c $(CORE)/usbaudio/usrp.c $(CORE)/usbaudio/pcm_slip.c
TESTS   += usrpTest

usrpTest: $(UAUDIO) $(wildcard $(CORE)/usbaudio/*.h)
	$(CC) $(CFLAGS) -Wshadow -o $@ $(UAUDIO) -lm

# The shared PCM stream and USRP on the network address (core/usbaudio/audio_mux.c, usrp_net.c) against fake
# gateway, radio core and board
UNET    := usrpNetTest.c $(CORE)/usbaudio/usrp_net.c $(CORE)/hostlink/hostlink_view.c $(CORE)/usbaudio/usrp.c $(CORE)/usbaudio/pcm_slip.c \
           $(CORE)/usbaudio/audio_mux.c $(CORE)/debuglink/dl_fmt.c
TESTS   += usrpNetTest

usrpNetTest: $(UNET) $(wildcard $(CORE)/usbaudio/*.h)
	$(CC) $(CFLAGS) -DCONFIG_P25=1 -DCONFIG_TX_DC_BLOCK=1 -DCONFIG_P25_PARROT=1 $(CORE_HAL) -DCONFIG_NET_USRP=1 -o $@ $(UNET) -lm

run: run-usbaudio
run-usbaudio: usrpTest usrpNetTest
	./usrpTest
	./usrpNetTest
.PHONY: run-usbaudio

# The minimal TCP (core/net/tcp.c) against a scripted peer; tshark checks the segments it wrote to tcpTest.pcap
TESTS   += tcpTest

tcpTest: tcpTest.c $(CORE)/net/tcp.c $(CORE)/net/tcp.h
	$(CC) $(CFLAGS) -Wshadow -o $@ tcpTest.c $(CORE)/net/tcp.c

run: run-tcp
run-tcp: tcpTest
	./tcpTest
ifneq ($(TSHARK),)
	@"$(TSHARK)" -r tcpTest.pcap -o ip.check_checksum:TRUE -o tcp.check_checksum:TRUE -T fields -e _ws.malformed -e _ws.expert.message 2>&1 \
		| grep -i -E "malformed|bad checksum|checksum.*incorrect" > tcpTest.expert || true
	@if [ -s tcpTest.expert ]; then echo "# tshark found problems in tcpTest.pcap"; cat tcpTest.expert; exit 1; else echo "# tshark: tcpTest.pcap has no malformed segments or bad checksums"; fi
endif
.PHONY: run-tcp

# The TCP services (core/net) through the real gateway and TCP, against a scripted TCP peer and fakes of the APRS
# engine and the radio core; tshark checks netSvcTest.pcap
NETSVC  := netSvcTest.c netSvcCases.c $(CORE)/net/net.c $(CORE)/hostlink/hostlink_view.c $(CORE)/net/tcp.c $(CORE)/net/kiss_tcp.c $(CORE)/aprs/kiss.c \
           $(CORE)/net/http.c $(CORE)/net/radio_ctl.c $(CORE)/net/rigctld.c $(CORE)/net/aprsis.c $(CORE)/net/webctl.c $(CORE)/net/ws.c \
           $(CORE)/dmr/ipGateway.c $(CORE)/debuglink/dl_fmt.c $(CORE)/ui/fmt.c $(CORE)/ui/i18n.c $(DATA)
TESTS   += netSvcTest

netSvcTest: $(NETSVC) netSvcFakes.h $(wildcard $(CORE)/net/*.h) $(CORE)/dmr/ipGateway.h gen/gz/http_assets_gen.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Igen/gz -Wshadow -DCONFIG_MDNS=0 -DCONFIG_TFTP=0 -DCONFIG_NET_USRP=1 -DCONFIG_NET_PPP=1 -DGFX_INDEXED=1 -o $@ $(NETSVC)

# The same as a radio without web control builds them (CONFIG_NET_WEBCTL=n): no /ws, the rest of HTTP as it is
TESTS   += netSvcTestNoWebctl
netSvcTestNoWebctl: $(NETSVC) netSvcFakes.h $(wildcard $(CORE)/net/*.h) $(CORE)/dmr/ipGateway.h gen/gz/http_assets_gen.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Igen/gz -Wshadow -DCONFIG_MDNS=0 -DCONFIG_TFTP=0 -DCONFIG_NET_USRP=1 -DCONFIG_NET_PPP=1 -DGFX_INDEXED=1 \
		-DCONFIG_NET_WEBCTL=0 -o $@ $(filter-out %/webctl.c %/radio_ctl.c %/ws.c,$(NETSVC))

run: run-netsvc
run-netsvc: netSvcTest netSvcTestNoWebctl
	./netSvcTestNoWebctl
	./netSvcTest
ifneq ($(TSHARK),)
	@"$(TSHARK)" -r netSvcTest.pcap -o ip.check_checksum:TRUE -o tcp.check_checksum:TRUE -T fields -e _ws.malformed -e _ws.expert.message 2>&1 \
		| grep -i -E "malformed|bad checksum|checksum.*incorrect" > netSvcTest.expert || true
	@if [ -s netSvcTest.expert ]; then echo "# tshark found problems in netSvcTest.pcap"; cat netSvcTest.expert; exit 1; else echo "# tshark: netSvcTest.pcap has no malformed segments or bad checksums"; fi
endif
.PHONY: run-netsvc

# WebSocket pieces for the HTTP server's /ws (core/net/ws.c): SHA-1, base64, the handshake, frame headers
TESTS   += wsTest
wsTest: wsTest.c $(CORE)/net/ws.c $(CORE)/net/ws.h
	$(CC) $(CFLAGS) -Wshadow -o $@ wsTest.c $(CORE)/net/ws.c

run: run-ws
run-ws: wsTest
	./wsTest
.PHONY: run-ws

# The SNMP agent (docs/spec/snmp.md): the BER codec against hand-worked X.690 encodings, SNMPv2c processing, the MIB and
# the notifications (snmpTest); then the agent on a loopback UDP socket against tools/rfoundry_snmp.py and, when installed,
# the system's SNMP command line tools (snmp_peer_check.sh)
# The encodings these tests check byte for byte carry RadioFoundry's name (core/product.h lets a build rename it)
SNMP_NAME := -DRFOUNDRY_PRODUCT='"RadioFoundry"'
SNMPLIB := $(CORE)/snmp/snmp.c $(CORE)/snmp/snmpBer.c $(CORE)/snmp/snmpMib.c
TESTS   += snmpTest snmpPeer

snmpTest: snmpTest.c $(SNMPLIB) $(wildcard $(CORE)/snmp/*.h)
	$(CC) $(CFLAGS) -Wshadow $(SNMP_NAME) -o $@ snmpTest.c $(SNMPLIB)

snmpPeer: snmpPeer.c $(SNMPLIB) $(wildcard $(CORE)/snmp/*.h)
	$(CC) $(CFLAGS) -Wshadow -o $@ snmpPeer.c $(SNMPLIB)

# The agent's firmware glue (snmp_agent.c: the USB and RF request paths, the RF mailbox and limits, settings, traps)
# on fakes of the radio, the settings and the gateway
TESTS   += snmpAgentTest
snmpAgentTest: snmpAgentTest.c fuzz.h $(CORE)/snmp/snmp_agent.c $(CORE)/app/temp.c $(CORE)/hostlink/hostlink_view.c $(SNMPLIB) $(DATA) $(wildcard $(CORE)/snmp/*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow $(SNMP_NAME) -DCONFIG_SNMP=1 -DCONFIG_DMR_IP_GATEWAY=1 -DCONFIG_HOTSPOT=0 -o $@ \
		snmpAgentTest.c $(CORE)/snmp/snmp_agent.c $(CORE)/app/temp.c $(CORE)/hostlink/hostlink_view.c $(SNMPLIB) $(DATA)

run: run-snmp
run-snmp: snmpTest snmpPeer snmpAgentTest
	./snmpTest
	./snmpAgentTest
ifneq ($(PYTHON),)
	./snmp_peer_check.sh
else
	@echo "# snmp_peer_check skipped (no python3)"
endif
.PHONY: run-snmp

# The HTTP status server's asset table (tools/gen_http_assets.py), gzip (CONFIG_NET_HTTP_GZIP) and plain, as the
# firmware compiles it: every entry decompresses (or is) its file in core/net/http_assets, at its path, with its type
HTTP_ASSETS := $(sort $(wildcard $(ROOT)/core/net/http_assets/*))
TESTS   += httpAssetsTest httpAssetsTestPlain

gen/gz/http_assets_gen.h: $(HTTP_ASSETS) $(ROOT)/tools/gen_http_assets.py
	@python3 -I $(ROOT)/tools/gen_http_assets.py --gzip $@ $(HTTP_ASSETS) > /dev/null
	@touch $@
gen/plain/http_assets_gen.h: $(HTTP_ASSETS) $(ROOT)/tools/gen_http_assets.py
	@python3 -I $(ROOT)/tools/gen_http_assets.py $@ $(HTTP_ASSETS) > /dev/null
	@touch $@
httpAssetsTest: httpAssetsTest.c $(CORE)/net/http_assets.h gen/gz/http_assets_gen.h
	$(CC) $(CFLAGS) -Igen/gz -o $@ httpAssetsTest.c
httpAssetsTestPlain: httpAssetsTest.c $(CORE)/net/http_assets.h gen/plain/http_assets_gen.h
	$(CC) $(CFLAGS) -Igen/plain -o $@ httpAssetsTest.c

run: run-httpassets
run-httpassets: httpAssetsTest httpAssetsTestPlain
	@mkdir -p out/http_gz out/http_plain
	./httpAssetsTest out/http_gz
	python3 -I $(ROOT)/tools/gen_http_assets.py --check out/http_gz $(HTTP_ASSETS)
	./httpAssetsTestPlain out/http_plain
	python3 -I $(ROOT)/tools/gen_http_assets.py --check out/http_plain $(HTTP_ASSETS)
.PHONY: run-httpassets

# core/dsp/fxp.h's products from 16-bit halves (what a C-SKY build without HI/LO runs) against the 64-bit ones, as the
# host builds it and as that core does (-DFXP_SPLIT16); and the full-rate codec's output the same either way
# -O1 because its 137 million checks take minutes at -O0. Optimizing turns on _FORTIFY_SOURCE where the compiler
# defaults it (Ubuntu's GCC: the CI runners), and its printf wrappers rely on always_inline, which CFLAGS'
# -D__attribute__(x)= removes, so they fail to compile: these are the only tests built optimized, hence no fortify
FXPOPT  := -O1 -U_FORTIFY_SOURCE
TESTS   += fxpHalvesTest fxpHalvesSplitTest mbeExactTest mbeExactSplitTest mbeExactOptsTest mbeExactOptsSplitTest
fxpHalvesTest: fxpHalvesTest.c $(CORE)/dsp/fxp.h
	$(CC) $(CFLAGS) -Wshadow $(FXPOPT) -o $@ fxpHalvesTest.c

fxpHalvesSplitTest: fxpHalvesTest.c $(CORE)/dsp/fxp.h
	$(CC) $(CFLAGS) -Wshadow $(FXPOPT) -DFXP_SPLIT16 -o $@ fxpHalvesTest.c

mbeExactTest: mbeExactTest.c $(MBE) $(wildcard $(CORE)/mbe/*.h) $(CORE)/dsp/fxp.h
	$(CC) $(CFLAGS) -Wshadow -o $@ mbeExactTest.c $(MBE) -lm

mbeExactSplitTest: mbeExactTest.c $(MBE) $(wildcard $(CORE)/mbe/*.h) $(CORE)/dsp/fxp.h
	$(CC) $(CFLAGS) -Wshadow -DFXP_SPLIT16 -o $@ mbeExactTest.c $(MBE) -lm

# The same with the MBE core's per-frame options built in (CONFIG_MBE_OPTS, on with the 2400 bit/s front end): the
# full-rate CRCs must not move, and the 2400 bit/s codec's own hold with either kind of product
mbeExactOptsTest: mbeExactTest.c $(MBE) $(MBE2400) $(FEC) $(wildcard $(CORE)/mbe/*.h) $(CORE)/dsp/fxp.h
	$(CC) $(CFLAGS) -Wshadow -DCONFIG_MBE2400=1 -o $@ mbeExactTest.c $(MBE) $(MBE2400) $(FEC) -lm

mbeExactOptsSplitTest: mbeExactTest.c $(MBE) $(MBE2400) $(FEC) $(wildcard $(CORE)/mbe/*.h) $(CORE)/dsp/fxp.h
	$(CC) $(CFLAGS) -Wshadow -DCONFIG_MBE2400=1 -DFXP_SPLIT16 -o $@ mbeExactTest.c $(MBE) $(MBE2400) $(FEC) -lm

run: run-mbe-halves
run-mbe-halves: fxpHalvesTest fxpHalvesSplitTest mbeExactTest mbeExactSplitTest mbeExactOptsTest mbeExactOptsSplitTest
	$(call summary,fxpHalvesTest)
	$(call summary,fxpHalvesSplitTest)
	$(call summary,mbeExactTest)
	$(call summary,mbeExactSplitTest)
	$(call summary,mbeExactOptsTest)
	$(call summary,mbeExactOptsSplitTest)
.PHONY: run-mbe-halves

# Each board's own host tests (boards/<id>/tests/host.mk): a fragment adds its tests to TESTS and a run-boards:: rule
# that builds and runs them. Sources stay in the board directory; the binaries are built here like the rest
run: run-boards
run-boards::
.PHONY: run-boards
-include $(wildcard $(ROOT)/boards/*/tests/host.mk)

# Every test in TESTS must be run by a group: run: $(TESTS) above expands before the later TESTS += lines, so a test
# missing from its group's run lines is built by no rule and run by none (two were, unnoticed). HELPERS are programs
# a test script drives, not tests of their own
HELPERS := pppPeer cpsSim snmpPeer homeKeysTestOff
run: check-run
check-run:
	@for t in $(filter-out $(HELPERS),$(TESTS)); do \
		grep -qE "(^|[[:space:];&|(])\./$$t([[:space:];>|)]|$$)|\(call summary,$$t\)" $(MAKEFILE_LIST) || \
			{ echo "tests/host: no run group runs $$t (add it to one, or to HELPERS)"; exit 1; }; done
.PHONY: check-run

# The web control page's set (CONFIG_NET_WEBCTL) in its own table: its index.html replaces the plain one, so the two
# can't share a table. A radio with a drawing, and a hand mic's if one has it, gives it its keys.json, radio.svg and
# mic.svg
WEBCTL_SVGS   := $(wildcard $(ROOT)/site/static/img/radios/src/*.svg)
WEBCTL_MIC    := $(firstword $(filter %-mic.svg,$(WEBCTL_SVGS)))
WEBCTL_BOARD  := $(if $(WEBCTL_MIC),$(notdir $(WEBCTL_MIC:-mic.svg=)),$(notdir $(basename $(firstword $(WEBCTL_SVGS)))))
WEBCTL_ASSETS := $(sort $(wildcard $(ROOT)/core/net/webctl_assets/*)) gen/webctl/keys.json gen/webctl/radio.svg \
	$(if $(WEBCTL_MIC),gen/webctl/mic.svg)
TESTS   += httpAssetsTestWebctl

gen/webctl/keys.json: $(ROOT)/tools/gen_webctl_assets.py $(WEBCTL_SVGS) $(ROOT)/boards/$(WEBCTL_BOARD)/$(WEBCTL_BOARD).h
	@python3 -I $(ROOT)/tools/gen_webctl_assets.py $(WEBCTL_BOARD) gen/webctl > /dev/null
gen/webctl/radio.svg gen/webctl/mic.svg: gen/webctl/keys.json
gen/webctl/http_assets_gen.h: $(WEBCTL_ASSETS) $(ROOT)/tools/gen_http_assets.py
	@python3 -I $(ROOT)/tools/gen_http_assets.py --gzip $@ $(WEBCTL_ASSETS) > /dev/null
	@touch $@
httpAssetsTestWebctl: httpAssetsTest.c $(CORE)/net/http_assets.h gen/webctl/http_assets_gen.h
	$(CC) $(CFLAGS) -Igen/webctl -o $@ httpAssetsTest.c

run: run-webctlassets
run-webctlassets: httpAssetsTestWebctl
	@mkdir -p out/http_webctl
	./httpAssetsTestWebctl out/http_webctl
	python3 -I $(ROOT)/tools/gen_http_assets.py --check out/http_webctl $(WEBCTL_ASSETS)
.PHONY: run-webctlassets

TESTS += hrc7000LcdcTest
# The LCD controller's byte loops, with its register writes recorded (the test includes lcdc.c)
hrc7000LcdcTest: hrc7000LcdcTest.c $(ROOT)/platform/hrc7000/lcdc.c
	$(CC) $(CFLAGS) -Wshadow -o $@ $<
run: run-hrc-lcdc
run-hrc-lcdc: hrc7000LcdcTest
	./hrc7000LcdcTest
.PHONY: run-hrc-lcdc

TESTS += hrc7000FmRxTest
# The APRS FM receive capture (fm_rx_audio.c): the harness stands in for the platform, the DMR glue and the RTOS heap
hrc7000FmRxTest: hrc7000FmRxTest.c $(ROOT)/platform/hrc7000/fm_rx_audio.c $(ROOT)/platform/hrc7000/fm_rx_audio.h \
	       $(ROOT)/drivers/modem/hrc7000/hrc7000.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Iwatchdog_stub -Wshadow -DCONFIG_APRS=1 -DCONFIG_APRS_AFSK=1 -DCONFIG_APRS_RX=1 \
		-DCONFIG_DMR=1 -o $@ $<
run: run-hrc-fm-rx
run-hrc-fm-rx: hrc7000FmRxTest
	./hrc7000FmRxTest
.PHONY: run-hrc-fm-rx

TESTS += hrc7000PcmTest
# The harness supplies the RTOS calls; existing empty headers keep it independent of target submodules.
hrc7000PcmTest: hrc7000PcmTest.c $(ROOT)/platform/hrc7000/audio_pcm.c $(ROOT)/platform/hrc7000/audio_pcm.h \
	       $(ROOT)/platform/hrc7000/prompt_fifo.h $(ROOT)/drivers/modem/hrc7000/hrc7000.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Iwatchdog_stub -Wshadow -DCONFIG_VOX=0 -o $@ $<
run: run-hrc-pcm
run-hrc-pcm: hrc7000PcmTest
	./hrc7000PcmTest
.PHONY: run-hrc-pcm

# Shared receive speech normalization, using generated PCM only.
TESTS += rxAgcTest
rxAgcTest: rxAgcTest.c $(CORE)/audio/rx_agc.c $(CORE)/audio/rx_agc.h $(CORE)/dsp/speech_meter.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ rxAgcTest.c $(CORE)/audio/rx_agc.c
run: run-rx-agc
.PHONY: run-rx-agc
run-rx-agc: rxAgcTest
	./rxAgcTest

# Compile and exercise the same playback and UI paths with receive normalization omitted.
TESTS += ambeVoiceNoAgcTest p25VoiceNoAgcTest uiFlowTestNoAgc
ambeVoiceNoAgcTest: ambeVoiceTest.c $(CORE)/dmr/ambe/ambeVoice.c $(CORE)/dmr/ambe/ambeFec.c
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_RX_AGC=0 -o $@ ambeVoiceTest.c $(CORE)/dmr/ambe/ambeVoice.c $(CORE)/radio/sigtone.c $(CORE)/radio/beep.c $(CORE)/dmr/ambe/ambeFec.c
p25VoiceNoAgcTest: $(CORE)/dsp/dc_block.h p25VoiceTest.c $(CORE)/p25/p25Voice.c $(MBE)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_P25=1 -DCONFIG_RX_AGC=0 -o $@ p25VoiceTest.c $(CORE)/p25/p25Voice.c $(MBE) -lm
uiFlowTestNoAgc: uiFlowTest.c $(UIDEPS)
	$(CC) $(UIFLAGS) -DCONFIG_RX_AGC=0 -DCONFIG_P25=1 -DCONFIG_NXDN=1 -o $@ uiFlowTest.c $(UIAPP) -lz

run: run-rx-agc-off
run-rx-agc-off: ambeVoiceNoAgcTest p25VoiceNoAgcTest uiFlowTestNoAgc
	./ambeVoiceNoAgcTest
	./p25VoiceNoAgcTest
	./uiFlowTestNoAgc
.PHONY: run-rx-agc-off

# P25 caller labels: shared DMR precedence, deferred flash reads, positive/negative caching and stale results
TESTS += callerNameTest
callerNameTest: callerNameTest.c $(CORE)/ui/ui_svc_caller.c $(CORE)/codeplug/contact_name.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_P25=1 -o $@ callerNameTest.c $(CORE)/ui/ui_svc_caller.c
# The NXDN ID directory as the radio reads it (docs/spec/nxdn-iddb.md): placement after each DMR database format,
# namespaces, and missing, cut short or corrupt directories
TESTS += nxdnIddbTest
nxdnIddbTest: nxdnIddbTest.c $(CORE)/codeplug/codeplug.c $(CORE)/codeplug/codeplug_kv.c $(CORE)/codeplug/codeplug_tag.c $(CORE)/codeplug/codeplug.h $(CORE)/codeplug/dmr_iddb.c $(CORE)/codeplug/dmr_iddb.h $(CORE)/storage/storage.c
	$(CC) $(CFLAGS) $(FLASH_HAL) -DCONFIG_NXDN=1 -DCONFIG_NXDN_ID_LOOKUP=1 -o $@ nxdnIddbTest.c $(CORE)/codeplug/codeplug.c $(CORE)/codeplug/codeplug_kv.c $(CORE)/codeplug/codeplug_tag.c $(CORE)/codeplug/dmr_iddb.c $(CORE)/storage/storage.c -lm
run: run-nxdn-iddb
run-nxdn-iddb: nxdnIddbTest
	./nxdnIddbTest
.PHONY: run-nxdn-iddb

# The same with NXDN caller labels (docs/spec/nxdn-iddb.md): another namespace in the shared cache
TESTS += callerNameNxdnTest
callerNameNxdnTest: callerNameTest.c $(CORE)/ui/ui_svc_caller.c $(CORE)/codeplug/contact_name.h
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_P25=1 -DCONFIG_NXDN=1 -DCONFIG_NXDN_ID_LOOKUP=1 -o $@ callerNameTest.c $(CORE)/ui/ui_svc_caller.c
run: run-caller-name
run-caller-name: callerNameTest callerNameNxdnTest
	./callerNameTest
	./callerNameNxdnTest
.PHONY: run-caller-name

p25VoiceCodecTest: $(CORE)/audio/rx_agc.c $(CORE)/audio/rx_agc.h $(CORE)/dsp/speech_meter.h $(CORE)/dsp/mic_gain.h $(CORE)/p25/p25_parrot.h $(CORE)/dsp/dc_block.h p25VoiceTest.c $(CORE)/p25/p25Voice.c $(CORE)/p25/p25Voice.h $(CORE)/dsp/tx_level.h $(MBE)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -DCONFIG_P25=1 -DCONFIG_P25_TX_AGC=1 -DCONFIG_TX_DC_BLOCK=1 -DCONFIG_TX_MIC_LIMITER=0 -DCONFIG_P25_PARROT=1 -o $@ $(CORE)/audio/rx_agc.c p25VoiceTest.c $(CORE)/p25/p25Voice.c $(MBE) -lm

# Runtime power metadata has its own bounded GET_VIEW section.
TESTS   += powerViewTest
POWERVIEW := powerViewTest.c $(CORE)/debuglink/debuglink_view_power.c $(CORE)/debuglink/dl_fmt.c
powerViewTest: $(POWERVIEW) $(ROOT)/hal/board.h $(CORE)/settings/settings.h $(wildcard $(CORE)/debuglink/*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/hal -Wshadow -o $@ $(POWERVIEW)
run: run-powerview
run-powerview: powerViewTest
	./powerViewTest
.PHONY: run-powerview
