<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright (c) 2026 David Behnke -->
---
title: Hotspot
group: Data and tools
order: 40
requires: HOTSPOT
summary: Use the radio as a DMR modem for MMDVMHost or Pi-Star, and as a single frequency repeater.
---
In hotspot mode the radio is a DMR modem for a computer with MMDVMHost, Pi-Star or a similar program. The computer
connects the radio to a DMR network, for example BrandMeister or TGIF. The radio sends and receives the calls of radios
near it on one frequency.
<!-- spec: docs/spec/mmdvm-protocol.md -->

The radio does not decode the voice in hotspot mode. Thus a radio without the AMBE codec file can be a hotspot.

Only the [Hotspot image](hotspot-image.md) has hotspot mode. The Normal image does not have it.

## What is necessary

- A computer with MMDVMHost (Linux or macOS), or a Raspberry Pi with a Pi-Star image.
- The USB cable of the radio, or its programming cable on a radio without USB.
- **Settings > Connections > Hotspot allowed** on. This is the default.

## Prepare MMDVMHost

Set the modem port of MMDVMHost to the serial port of the radio. Use a simplex DMR hotspot. These are the important
lines of `MMDVM.ini`:

```
[General]
Duplex=0

[Info]
RXFrequency=438800000
TXFrequency=438800000

[Modem]
Protocol=uart
UARTPort=/dev/ttyACM0
UARTSpeed=115200

[DMR]
Enable=1
ColorCode=1

[DMR Network]
Enable=1
Slot1=0
Slot2=1
```

- On Linux the port is `/dev/ttyACM0` or the next number. On macOS it is `/dev/cu.usbmodem` and a number.
- Use one frequency for receive and transmit. The frequency must be in a band of the radio.
- The radio uses timeslot 2 only. Set network slot 2 on and slot 1 off.
- On USB the radio does not use the baud rate. The value 115200 is correct.
- `RFLevel` selects a power step. The [transmit limits](#transmit-limits) keep the power at 25 % or lower: on most
  radios, the second power step.
- For a DMR hotspot, set the other modes to off. The radio refuses P25, POCSAG and FM, and each mode that the sections
  below do not name. YSF, NXDN and M17 have their own sections.

On Pi-Star, select a USB MMDVM modem on the serial port of the radio, and use the settings above.

The radio gives its name to the computer as Crucible, the radio model and the firmware version.

## Start and stop

The radio starts hotspot mode when the computer opens the port and sends its first request. The screen then shows the
hotspot screen: the state, the last call and its age, the frequency, the color code and the power. Larger screens
also show the calls before the last call, under **Earlier**. Push **OK**, **6**, **9** and **5**
(**Tools > Hotspot**) to see how to start hotspot mode.

In hotspot mode:

- **\*** changes between the hotspot screen and the diagnostics page.
- **PTT** does not transmit. The radio shows "Hotspot mode: PTT off".
- When the computer asks for a CW ID, the radio sends it in Morse on FM, on the hotspot frequency.

The radio stops hotspot mode and goes back to its channel when:

- you push **OK** two times, or hold **Back**. The first **OK** shows "OK again to stop";
- the computer closes the port, or you disconnect the cable;
- the computer sends nothing for 20 s.

To prevent hotspot mode, set **Settings > Connections > Hotspot allowed** to off.

## Transmit limits

The makers design mobile and portable radios for short transmissions. As a hotspot or SFR, the radio limits its
transmissions to keep its power amplifier cool. Earlier releases did not have these limits.

| Limit | Value | What the radio does |
|---|---|---|
| Power | ≤ 25 % | `RFLevel` 25 or higher gives this power, also the Pi-Star default of 100. On most radios this is the second power step. |
| Longest transmission | 180 s | It stops a transmission at this time. |
| Duty cycle | 50 % over 10 min | It keeps a count. The count increases while the radio transmits, and decreases at the same rate while it does not. A full count stops the transmission. |
| Cool-down after 180 s | ≥ 20 s | It does not transmit for this time, and longer while the count is more than half full. |
| Cool-down after a full count | about 5 min | It does not transmit until the count is half full. |

The count becomes full after 10 minutes more transmission than quiet time. For example, 3 minutes on air and 1
minute quiet, again and again, fills it in about 20 minutes. If the radio transmits for half of the time or less, the
count does not become full.
<!-- spec: docs/spec/mmdvm-protocol.md#215-the-transmit-guard -->

The limits count time, not power. A lower `RFLevel` does not change them, and you cannot change them. They are the
same on each radio.

The limits do not replace a check of your station. You choose the power and the duty cycle. Make sure that the radio
stays cool when it operates for a long time.

### What you see during a cool-down

- The radio receives and sends the calls that it hears to the network.
- The radio does not transmit. Calls from the network do not go out.
- MMDVMHost and Pi-Star show a NAK from the modem for each frame from the network. They then see that the modem has
  no space for frames.
- The hotspot screen shows **COOLING**.
<!-- unsure: MMDVMHost's log text for a NAK (Dave, Pi-Star check, step 6) -->

If a stop after 180 s occurs often, make the calls shorter. If a long cool-down occurs often, the hotspot transmits
for more than half of the time: use a network with less traffic, or fewer talkgroups.

## M17 in hotspot mode
<!-- requires: HOTSPOT_M17 -->
<!-- spec: docs/spec/hotspot-m17.md -->
The hotspot can also be an M17 modem for MMDVMHost with M17Gateway. The computer codes the M17 frames, and the radio
sends and receives them. The radio does not decode the voice.

For an M17 hotspot, set DMR to off and M17 to on. These lines of `MMDVM.ini` are different from the DMR lines above:

```
[DMR]
Enable=0

[DMR Network]
Enable=0

[M17]
Enable=1
CAN=0

[M17 Network]
Enable=1
LocalAddress=127.0.0.1
LocalPort=17011
GatewayAddress=127.0.0.1
GatewayPort=17010
```

- `CAN` is the channel access number of the radios near the hotspot (0 to 15). MMDVMHost checks it, not the radio.
- Set the reflector in M17Gateway.
- With DMR and M17 both on, the radio listens for DMR. The radio does not hear an M17 call from a radio near it.
- The hotspot screen shows M17, the CAN of the last call and the callsigns of the last call. `@ALL` is a call to all
  stations.
- While M17 is on, MMDVM SFR does not start. The radio is a simplex hotspot.

## NXDN in hotspot mode
<!-- requires: HOTSPOT_NXDN -->
<!-- spec: docs/spec/hotspot-nxdn.md -->
The hotspot can also be an NXDN modem for MMDVMHost with NXDNGateway. The computer codes the NXDN frames, and the radio
sends and receives them. The radio does not decode the voice. The hotspot uses NXDN at 4800 bit/s, as MMDVMHost does.

For an NXDN hotspot, set DMR to off and NXDN to on. These lines of `MMDVM.ini` are different from the DMR lines above:

```
[DMR]
Enable=0

[DMR Network]
Enable=0

[NXDN]
Enable=1
RAN=1

[NXDN Network]
Enable=1
Protocol=Icom
LocalAddress=127.0.0.1
LocalPort=14021
GatewayAddress=127.0.0.1
GatewayPort=14020
```

- `RAN` is the radio access number of the radios near the hotspot (0 to 63). MMDVMHost checks it, not the radio.
- Set the reflector in NXDNGateway.
- With DMR and NXDN both on, the radio listens for DMR. The radio does not hear an NXDN call from a radio near it.
- The hotspot screen shows NXDN, the RAN of the last call and the unit ID and group of the last call.
- MMDVM SFR can start while NXDN is on.
<!-- unsure: NXDN through the hotspot is tested on a computer only. Does a call go through MMDVMHost and NXDNGateway on a radio? -->

## YSF in hotspot mode
<!-- requires: HOTSPOT_YSF -->
<!-- spec: docs/spec/hotspot-ysf.md -->
The hotspot can also be a YSF modem for MMDVMHost with YSFGateway. The computer codes the YSF frames, and the radio
sends and receives them. The radio does not decode the voice.

For a YSF hotspot, set DMR to off and System Fusion to on. These lines of `MMDVM.ini` are different from the DMR lines
above:

```
[DMR]
Enable=0

[DMR Network]
Enable=0

[System Fusion]
Enable=1
LowDeviation=0

[System Fusion Network]
Enable=1
LocalAddress=127.0.0.1
LocalPort=3200
GatewayAddress=127.0.0.1
GatewayPort=4200
```

- `LowDeviation=1` sets a lower deviation, for radios that use a low deviation hotspot. Use 0 for other radios.
- Set the reflector and the DG-ID in YSFGateway.
- With DMR and YSF both on, the radio listens for DMR. The radio does not hear a YSF call from a radio near it.
- The hotspot screen shows YSF, the DG-ID of the last call and the callsigns of the last call. `ALL` is a call to all
  stations.
- MMDVM SFR can start while YSF is on.
<!-- unsure: YSF through the hotspot is tested on a computer only. Does a call go through MMDVMHost and YSFGateway on a radio? -->

## MMDVM SFR
<!-- requires: SFR -->
<!-- spec: docs/spec/sfr.md -->
In MMDVM SFR (single frequency repeater) the hotspot repeats a call from timeslot 1 on timeslot 2 of the same
frequency. It also sends the call to the network. Radios near the hotspot hear both.

To start MMDVM SFR, set `Duplex=1` in MMDVMHost and set the receive and transmit frequencies equal. `Duplex=0` or two
different frequencies stop it. An M17 mode that is on also stops it. An NXDN or YSF mode that is on does not
stop it.

## Standalone SFR
<!-- requires: SFR -->
This feature is experimental. Some calls through a standalone SFR do not come through, and between some radios no call
comes through.

A channel can be a single frequency repeater without a computer. A different channel can be a user of that repeater.
Set the SFR role of the channel on the **Codeplug** page. The channel must have one frequency for receive and transmit.

In the DMR VFO, **Tools > Single-freq repeater** sets a role with no change to the channels. **Role** selects Off, User,
User (ERDM), Repeater or Repeater (ERDM style). **Inbound slot** selects TS1 or TS2.

| Role | What the radio does |
|---|---|
| Repeater | Repeats each call from the inbound slot on the other slot, 90 ms later. **PTT** does not transmit. |
| User | Transmits on the inbound slot, at the time that the repeater sets. Plays the copy that the repeater sends. |

All radios on the frequency must use the same inbound slot.

### SFR receive
<!-- requires: SFR_DUALPATH_RX -->
**Settings > Talk & listen > SFR receive** lets a user also take the copy of the talker. With **Dual-path RX**, the
radio takes each damaged voice frame from the other copy.

### SFR CW ID
<!-- requires: SFR_CWID -->
**Settings > Talk & listen > SFR CW ID** makes a repeater send its callsign in Morse every 5 to 30 minutes, after
traffic.

## Two radios as a duplex repeater
<!-- requires: HOTSPOT_SPLIT -->
<!-- spec: docs/spec/split-duplex.md -->
This feature is experimental. Two radios, each on a port of one computer, operate as one full duplex repeater. One radio
receives and the other transmits. The computer runs `tools/split_duplex_host.py` from the Crucible source.
