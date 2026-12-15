# SPDX-License-Identifier: MIT
# Copyright (c) 2026 David Behnke
# Crucible's feature defaults, read after the board's and platform's config.mk and before config/features.mk, so a
# board's own setting or the command line still wins (CRUCIBLE.md). Nothing is removed from the tree: what Crucible
# doesn't ship is only off by default here, and upstream files stay untouched.

# Trunking (DMR Tier III, P25 trunked): not shipped. Off leaves the flash and RAM YSF needs on the smaller radios
CONFIG_DMR_TRUNK ?= n
CONFIG_P25_TRUNK ?= n
# P25 Phase 2 receive is part of P25 trunking (it needs CONFIG_P25_TRUNK): off with it
CONFIG_P25_PHASE2 ?= n
# ... and out of the maximal configuration, which CI builds with every switch on that the board supports
MAXIMAL_SKIP += DMR_TRUNK P25_TRUNK P25_PHASE2

# English only (Dave, 2026-12-11): Spanish is off on every radio, for about 25 KB of flash. The catalogs and their checks
# stay, and the maximal build still builds Spanish where it fits. Without a language the fonts lose their accented
# letters too, so a name with one (É, Ñ, ü) would show it plain: the letters (about 6 KB) stay, except on a radio whose own
# config.mk already leaves Spanish out (and out of the maximal build, where it skips Spanish)
ifeq ($(CONFIG_LANG_ES),)
CONFIG_FONT_LATIN1 ?= y
endif
ifneq ($(filter LANG_ES,$(MAXIMAL_SKIP)),)
MAXIMAL_SKIP += FONT_LATIN1
endif
CONFIG_LANG_ES ?= n

# Keep DMR emergency alarms and alerts out of Crucible images.
CONFIG_DMR_EMERGENCY ?= n
MAXIMAL_SKIP += DMR_EMERGENCY

# The MMDVM hotspot (split duplex and its M17, NXDN and YSF modes with it) and the single frequency repeater are in the
# Hotspot image only (config/crucible-variants/hotspot.mk; KF8S 2026-12-09), on every radio: the normal image leaves
# their flash to the radio's own modes. Zone sharing over DMR data (18 KB) is off on every radio. CONFIG_<switch>=y on
# the command line builds one back
CONFIG_HOTSPOT ?= n
CONFIG_SFR ?= n
CONFIG_ZONE_SHARE ?= n
# The radio's web control page, and what programs do over its /ws, is on one radio only (Dave, 2026-12-11; about 15 KB).
# The HTTP server stays on the others: its /api/usb is how the flasher gets a radio out of network mode
ifneq ($(BOARD),md9600)
CONFIG_NET_WEBCTL ?= n
endif
# The hotspot's modes follow the hotspot (config/features.mk): its M17 mode (6 KB, u122) where M17 is on, its NXDN
# (1.2 KB) and YSF (1 KB) modes where NXDN or YSF and the air interface are. The hotspot image
# (config/crucible-variants/hotspot.mk) turns them on on every radio. In the maximal configuration they keep the
# radio's default, split duplex and the air modes too (else they are turned on where the hotspot is): the maximal
# build checks what the radio ships, plus the rest
MAXIMAL_SKIP += HOTSPOT HOTSPOT_SPLIT HOTSPOT_M17 HOTSPOT_NXDN HOTSPOT_YSF HOTSPOT_DSTAR SFR ZONE_SHARE
# With the hotspot (an older default), an HR_C7000 radio's maximal configuration doesn't fit with every language: Chinese and its CJK
# glyphs (about 50 KB) and French (21 KB) stay out of it. With French and the hotspot's M17 mode, the fullest of them
# is about 9 KB over. No shipped build changes: no Crucible radio ships Chinese, so none builds
# it in CI either, and the STM32F4 radios' maximal builds still build French. A build that needs one turns it on
ifeq ($(PLATFORM),hrc7000)
MAXIMAL_SKIP += LANG_ZH LANG_DEFAULT_ZH CJK_GLYPHS LANG_FR LANG_DEFAULT_FR
endif
# The call screens and Home of 0.12.0 (u208, u211): the callsign twice as large, the receive meter as a slope, Home's
# details in color and the last stations heard. On in every Crucible build; built off in CI (crucible.toml [ci] matrix).
# The callsign follows the caller details it is drawn with, the colors the color menus (a mono display draws none) and the
# list of stations DMR, as the rest of the digital Home does (recursive: features.mk's defaults are read at use)
CONFIG_CALLER_BIG ?= $(CONFIG_CALLER_DETAILS)
CONFIG_SIGNAL_SLOPE ?= y
CONFIG_HOME_COLORS ?= $(CONFIG_UI_COLOR)
CONFIG_HEARD_LIST ?= $(CONFIG_DMR)
# Home's number keys (u209): a setting makes them shortcuts, Search until the user changes it
CONFIG_HOME_KEYS ?= y
# The menus (u210): the same key numbers on every radio, and a grid of icons on a color display (a setting: Grid or List)
CONFIG_MENU_GRID ?= y
# The backlight test is a bench tool, off in every release; with it the smallest maximal build was over by 404 B
MAXIMAL_SKIP += BACKLIGHT_TEST

# M17 voice (docs/crucible/adr/006-m17.md 9): on in every Crucible build since its gate passed, a clean two-way call
# between an STM32F4 radio and a C-SKY one (7f5b1f5a, 2026-11-28). CONFIG_M17=n on the command line builds without
# it; CI builds that too (crucible.toml [ci] matrix)
CONFIG_M17 ?= y

# D-STAR is out of the release images and the maximal build.
CONFIG_DSTAR ?= n
MAXIMAL_SKIP += DSTAR DSTAR_TX HOTSPOT_DSTAR MBE2400

# Voice prompts from a voice pack (u80, ADR 011, docs/spec/voice-prompts.md): on in every Crucible build of a radio
# with a voice area; it speaks only once a pack is loaded. About 8.4 KB on the STM32F4 radios and 9 KB on the C-SKY one
# (2026-12-03). A board that lists it as not written (no voice area yet) keeps it off: this file is read before that
# list's defaults. CONFIG_VOICE_PROMPTS=n on the command line builds without it; CI builds that too. It plays through
# the beeper, so it follows CONFIG_BEEP (recursive: features.mk's default is read at use), as SIG_TONES does
ifeq ($(filter VOICE_PROMPTS,$(BOARD_NOT_WRITTEN) $(BOARD_UNSUPPORTED)),)
CONFIG_VOICE_PROMPTS ?= $(CONFIG_BEEP)
endif
# Hand mic speaker (RadioFoundry #1716, hal_radio_t.speaker_select): off. Settings > Sound > Speaker (hal_audio_t.speaker_route,
# radio-features.md 4.6) already picks the hand mic speaker on the radio that has one, and two settings on the same
# enables would disagree. One way to do a thing (AGENTS.md rule 4)
CONFIG_SPEAKER_SELECT ?= n
# ... and out of the maximal build: on, its Off default would override a stored Speaker choice at every start-up
MAXIMAL_SKIP += SPEAKER_SELECT
# MDC-1200 PTT ID on FM (u87, from a GPL multi-mode fork, CREDITS.md): on wherever APRS on FM is built (its AFSK sender plays the burst;
# a variant without it has none). Receive follows APRS receive, so a radio without that only sends
CONFIG_MDC1200 ?= $(CONFIG_APRS_AFSK)

# The STM32F4 radios run M17 at the edge of their RAM: these network services, little used on a handheld, are off there
# to give M17 room (measured with CONFIG_M17=y: main RAM -8 KB and flash -31 KB on each; on one, the radio task's free
# stack 112 -> 512 B). The web control page, HTTP API, APRS-IS, KISS and the DMR IP gateway stay. They are out of the
# maximal build here too: no release turns them on, and with them that build no longer fits the smallest app region
# (0.8.0's tools). The C-SKY radios' maximal builds still compile them
ifeq ($(PLATFORM),stm32f4)
CONFIG_SNMP ?= n
CONFIG_DMR_CONTROL_STATION ?= n
CONFIG_NET_USRP ?= n
CONFIG_NET_RIGCTL ?= n
CONFIG_MDNS ?= n
CONFIG_TFTP ?= n
MAXIMAL_SKIP += SNMP DMR_CONTROL_STATION NET_USRP NET_RIGCTL MDNS TFTP
# Voice capture, a receive-test diagnostic no release ships (about 270 B), stays out of their maximal build: with
# every switch on, the largest of them had 8 B of flash left (u108, 2026-12-03). The C-SKY maximal builds still
# compile it
MAXIMAL_SKIP += VOICE_CAPTURE
# The Backlight tests too, a bench tool off in every release: with the Experimental squelch, then on in every release,
# the largest overflowed by 972 B (u111, 2026-12-03). The C-SKY maximal builds still compile it
MAXIMAL_SKIP += BACKLIGHT_TEST
# And Spanish, which no release ships (above): with the number keys' holds (u105) the largest overflowed by 828 B. The
# accented letters, which releases have, stay. The C-SKY maximal builds still build Spanish
MAXIMAL_SKIP += LANG_ES
endif

# Out of the maximal build as well: switches no Crucible build ships (off in config/features.mk). Italian with the
# default-language choices (22 KB), the anti-aliased fonts (16 KB) and the voice capture tool cost the maximal build
# 29.5 KB that no user gets, the room a new mode needs (u101: D-STAR overflowed one C-SKY radio's maximal build by 6 KB).
# Vibrate too: no Crucible radio has a motor; with 0.9.0 and 0.10.0 merged, the largest C-SKY maximal build was over by
# 216 B with it (2026-12-03). The Experimental squelch too, off from 0.13.0 (about 2.1 KB of flash and 224 B of RAM on
# an Arm radio). A radio whose own config.mk turns one on keeps it in its maximal build
MAXIMAL_SKIP += $(foreach f,FONT_AA LANG_IT LANG_DEFAULT_ES LANG_DEFAULT_IT VOICE_CAPTURE VIBRATE SQL_TONE_HOLD,$(if $(filter y,$(CONFIG_$(f))),,$(f)))

# Hold Mic input auto out of release builds while we investigate the transmit watchdog resets (u155).
CONFIG_MIC_AUTO ?= n
MAXIMAL_SKIP += MIC_AUTO

# Opinionated audio defaults (KF8S, 2026-11-29; ADR 003, revision 1): each firmware change sets Mic AGC, Digital AGC RX
# and Digital AGC TX On at its first start. Users can turn them Off; the next release sets them On again
CONFIG_AUDIO_AGC_ON_UPDATE ?= y

# The board opts into the digital TX stage after its mic path is reviewed. The metadata name predates the shared stage.
ifeq ($(BOARD_DMR_TX_AUDIO_STAGE),y)
CONFIG_TX_AGC2 ?= $(if $(and $(filter y,$(CONFIG_TX_MIC_LIMITER)),$(filter y,$(CONFIG_TX_DC_BLOCK))),y,n)
CONFIG_TX_DEESS ?= $(CONFIG_TX_AGC2)
else
MAXIMAL_SKIP += TX_AGC2 TX_DEESS
ifneq ($(filter y,$(CONFIG_TX_AGC2) $(CONFIG_TX_DEESS)),)
$(error CONFIG_TX_AGC2 and CONFIG_TX_DEESS need BOARD_DMR_TX_AUDIO_STAGE=y)
endif
endif

# Tools > RSSI graph (u89, from lyra XE1POC's fork, CREDITS.md): on for every Crucible radio that has the
# signal meter it reads; built off in CI (crucible.toml [ci] matrix)
CONFIG_RSSI_GRAPH ?= $(CONFIG_SIGNAL_METER)
# Experimental squelch (Regula u111): off from 0.13.0 (Dave, 2026-12-11). It was On-Auto by default on the DM-32UV and
# DM-36; the FM squelch value with an RSSI credit over a learned floor (u193, BOARD_FD6818_FM_SQL_RSSI) replaces it on
# both, the DM-36 with the DM-32UV's offsets (not yet checked on a DM-36). The code stays; a build with it on
# (CONFIG_SQL_TONE_HOLD=y) reads the choice a radio stored before. Out of the maximal build with the other switches no
# Crucible build ships (above)
CONFIG_SQL_TONE_HOLD ?= n
