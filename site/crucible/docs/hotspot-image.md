<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright (c) 2026 David Behnke -->
---
title: Hotspot image
group: Data and tools
order: 41
requires: HOTSPOT SFR
summary: Install the Hotspot image, and use the radio as the RF part of an MMDVM hotspot or repeater.
---
The Hotspot image is a second firmware for each radio. With it, the radio is the RF part of an MMDVM hotspot or
repeater. A computer with Pi-Star or MMDVMHost does the network work. The radio sends and receives the calls.

The Hotspot image has the hotspot in DMR, YSF, NXDN and M17, and the single frequency repeater (SFR). The radio also
operates as a radio in DMR, FM, YSF, NXDN and M17. The image does not have P25, APRS or scan. For a radio that
you use to talk, use the Normal image. The Normal image does not have the hotspot.

The {{boards/d578uv}} has no Hotspot image yet. Its DMR chip keeps the voice frames, so the hotspot and SFR cannot
operate on it.

## Install the Hotspot image

Use the Crucible installer, as for each update. The installer shows an **Image** choice for each radio.

1. Connect the radio, as on the **Update** page.
2. Under **Image**, select **Hotspot**.
3. Read the warning. Then select **I want the Hotspot image**.
4. Select a version, and click **Update**.

Your settings and channels stay. Each later update keeps the image that the radio has.

To return to the Normal image, do the same steps and select **Normal**. Then the radio has all the modes again. A
hotspot or repeater that uses the radio stops.

## One radio as a hotspot

Connect the radio to the computer with its USB cable. Then prepare Pi-Star or MMDVMHost as
[Prepare MMDVMHost](hotspot.md#prepare-mmdvmhost) tells: a simplex DMR hotspot, one frequency, network slot 2. The
[Hotspot](hotspot.md) page also tells how to use YSF, NXDN and M17.

The radio does not decode the voice. Thus the AMBE codec file is not necessary.

## One radio as a single frequency repeater

In MMDVM SFR, the radio repeats each call from timeslot 1 on timeslot 2 of the same frequency. It also sends the call
to the network. Use MMDVMHost: Pi-Star cannot start the SFR. These lines of `MMDVM.ini` are different from the hotspot
lines:

```
[General]
Duplex=1

[Info]
RXFrequency=438800000
TXFrequency=438800000
```

- The receive and transmit frequencies must be equal. With two different frequencies, the radio is a simplex hotspot,
  but MMDVMHost operates as for a duplex modem.
- The radios near the repeater transmit on timeslot 1 and listen on timeslot 2.
<!-- spec: docs/spec/mmdvm-protocol.md#6-our-extensions-not-part-of-mmdvm -->

[MMDVM SFR](hotspot.md#mmdvm-sfr) on the Hotspot page tells more about the SFR.

## Two radios as a duplex repeater
<!-- requires: HOTSPOT_SPLIT -->

This feature is experimental. Two radios, each on a USB port of one computer, operate as one full duplex repeater. One
radio receives on the input frequency. The other radio transmits on the output frequency. Pi-Star or MMDVMHost
operates the two radios as one duplex modem.
<!-- spec: docs/spec/split-duplex.md#87-the-bridge -->

A program from the Crucible source, `tools/split_duplex_bridge.py`, is the link between MMDVMHost and the radios.
MMDVMHost sends its modem data to this program on the same computer, through a network port.

### Examine MMDVMHost

The bridge operates only with an MMDVMHost that has the UDP modem. An MMDVMHost from before 2020 does not have it, and it cannot
use the bridge. To examine your MMDVMHost, type this command:
<!-- unsure: is 2020 the year the UDP modem came into MMDVMHost? -->

```
grep -c ModemAddress /usr/local/bin/MMDVMHost
```

- The result is 1 or more: your MMDVMHost has the UDP modem.
- The result is 0: update Pi-Star or MMDVMHost before you continue.

### Install the bridge

1. Put the Crucible source on the computer, in `/opt/crucible`.
2. Make sure that Python 3 and the Python package `pyserial` are on the computer.
3. Connect the two radios with their USB cables.
4. Find the name of each radio port in `/dev/serial/by-id`.
5. Use `--info` on each port to see which radio is which.
6. Copy the three files from `/opt/crucible/tools/split-duplex/`, as the first lines of the `.service` file tell.
7. In `/etc/default/split-duplex-bridge`, write the transmit radio port at `TX` and the receive radio port at `RX`.
<!-- unsure: on Pi-Star, does the disk have to be made writable first (rpi-rw)? Is pyserial already installed? -->

```
python3 /opt/crucible/tools/split_duplex_bridge.py --info /dev/serial/by-id/usb-...
```

The names in `/dev/serial/by-id` stay the same after a restart. A name such as `/dev/ttyACM0` can change.

### Prepare MMDVMHost

Set these lines in the MMDVMHost file. On Pi-Star, use the expert editor for MMDVMHost.

```
[General]
Duplex=1

[Modem]
Protocol=udp
ModemAddress=127.0.0.1
ModemPort=3334
LocalAddress=127.0.0.1
LocalPort=3335
```

- Keep `RXFrequency` and `TXFrequency` in `[Info]` at the input and output frequencies of the repeater.
- The bridge reads the frequencies, the color code and `RFLevel` from this file.
- The two addresses are the computer itself. Do not use a different address: the bridge accepts data from one address
  only.
<!-- unsure: does a save on Pi-Star's main configuration page write over the [Modem] lines? -->

### Start the repeater

1. Type `sudo systemctl enable --now split-duplex-bridge`.
2. Restart MMDVMHost, or restart the computer.

The bridge starts the two radios first. When they are ready, MMDVMHost opens the modem. This takes some seconds. If a
radio is not connected, MMDVMHost waits. It starts when the two radios operate.

If a radio stops, the transmitter stops at once, and MMDVMHost stops the repeater. When the radio operates again, the
repeater starts again.

A radio near the repeater must send a repeater wake-up before its call. A radio set for a repeater channel does this.

The bridge sends a CW ID from MMDVMHost to the radio that transmits. The radio sends the ID only when it does not
transmit a call and is not in its cool-down; then MMDVMHost tries again later. During the ID, the repeater does not
pass calls.

Keep the two antennas apart, and use two frequencies far apart in the band. A transmitter near a receiver can make
the receiver deaf.

## Transmit limits

The radio limits its transmissions in each role, also in a duplex repeater.
[Transmit limits](hotspot.md#transmit-limits) on the Hotspot page gives the limits and tells what you see during a
cool-down.

In a duplex repeater, the time on air of the transmit radio fills the duty cycle count. A full count stops the
transmit radio, and the repeater does not transmit until the cool-down ends.

The limits do not replace a check of your station. You choose the power and the duty cycle. Make sure that the radio
stays cool when it operates for a long time.
