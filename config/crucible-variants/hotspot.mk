# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
## title: Hotspot
## summary: For an MMDVM hotspot or repeater with Pi-Star or MMDVMHost: DMR, YSF, NXDN and M17. Leaves out P25, D-STAR, APRS and scan.
##
## A Crucible release variant (make VARIANT=hotspot), for the radios crucible.toml [[variants]] names
## (docs/crucible/adr/013-md9600-repeater-image.md, revision 2). Unlike RadioFoundry's variants (config/variants/), it
## also turns switches on: it is read before the board's config.mk and config/crucible.mk, so its ?= wins over both. It
## lives in its own folder so that RadioFoundry's site, which shows config/variants/ as presets of every radio, never
## lists it.

# On: the radio as the RF modem for MMDVMHost over USB, one radio as a simplex hotspot or SFR, two as a duplex repeater.
# Split duplex is not set here: it follows the hotspot (config/features.mk), so a board whose config.mk turns it off
# (not written there) keeps it off, which a ?= y here, read first, would undo
CONFIG_HOTSPOT ?= y
CONFIG_SFR ?= y

# The hotspot's modes beside DMR (the owner, 2026-12-04). Each needs its radio mode, so the radio is also a YSF, NXDN
# and M17 radio; FM stays a radio mode. The hotspot modes are not set here: each follows its radio mode
# (config/features.mk), so VARIANT=hotspot CONFIG_M17=n builds without the M17 hotspot
CONFIG_YSF ?= y
CONFIG_NXDN ?= y
CONFIG_M17 ?= y

# No hotspot mode for these, so not in the image
CONFIG_P25 ?= n
CONFIG_DSTAR ?= n
# and what follows them or a hotspot doesn't use: YSF VW needs P25; positions in calls, the NXDN scrambler and M17 capture are radio tools
CONFIG_YSF_VW ?= n
CONFIG_YSF_POSITION ?= n
CONFIG_NXDN_SCRAMBLER ?= n
CONFIG_M17_TX_CAPTURE ?= n

# Not hotspot work
CONFIG_APRS ?= n
CONFIG_SATELLITE_TLE ?= n
CONFIG_GPS_SKY ?= n
CONFIG_GPS_UTM ?= n
CONFIG_AM_RX ?= n
CONFIG_BCAST_FM ?= n

# A hotspot stays on its channel
CONFIG_SCAN ?= n
CONFIG_MODE_SEARCH ?= n
CONFIG_DUAL_WATCH ?= n
CONFIG_ZONE_PRIORITY ?= n

# The Pi does the network, and the host link is the hotspot's
CONFIG_DMR_IP_GATEWAY ?= n
CONFIG_USB_NETWORK ?= n
CONFIG_NET_PPP ?= n
CONFIG_NET_TCP ?= n
CONFIG_DMR_UDP_COMPRESS ?= n
CONFIG_ZONE_SHARE ?= n

# Radio-side DMR features a hotspot modem does not use
CONFIG_DMR_PRIVACY ?= n
CONFIG_DMR_AES ?= n
CONFIG_DMR_TMS ?= n
CONFIG_DMR_ARS ?= n
CONFIG_DMR_LRRP ?= n
CONFIG_DMR_GPS ?= n
CONFIG_DMR_SMS ?= n
CONFIG_DMR_ROAMING ?= n
CONFIG_DMR_TRUNK ?= n

# Handheld and operator features
CONFIG_MIC_TEST ?= n
CONFIG_MIC_AUTO ?= n
CONFIG_RSSI_GRAPH ?= n
CONFIG_MDC1200 ?= n
CONFIG_SQL_TONE_HOLD ?= n
CONFIG_BATTERY_SAVE ?= n
CONFIG_VOX ?= n
