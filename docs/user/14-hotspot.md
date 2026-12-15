<!-- SPDX-License-Identifier: MIT AND GPL-3.0-or-later -->
<!-- Copyright (c) 2026 Henri Lavikainen OH6HL (changes) -->
<!-- Copyright (c) 2026 David Behnke -->

# Hotspot Mode

In hotspot mode the radio is a DMR modem for a computer running MMDVMHost, Pi-Star or a similar host. The host
connects the radio to a DMR network (BrandMeister, TGIF and others). The radio carries the calls to and from radios
nearby on one frequency. The radio speaks the MMDVM modem protocol over its serial port. On radios with USB this is
the USB serial port. On radios without USB it is the programming cable ([Radio reference](23-radios.md)).

Some radios leave hotspot mode out of their default image. On those radios **Tools > Hotspot** is dimmed. The
[Radio reference](23-radios.md) lists them and says where hotspot mode is verified.

## What you need

- A computer with MMDVMHost (Linux, macOS), or a Pi-Star style image on a Raspberry Pi.
- The radio's USB cable, or its programming cable on a radio without USB.
- The codec isn't needed: the radio passes the DMR frames through without decoding the voice.
- **Settings > Connections > Hotspot allowed** on (the default).

## Setting up MMDVMHost

Point MMDVMHost's modem at the radio's serial port and run it as a simplex DMR hotspot. The parts of `MMDVM.ini` that
matter:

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

- On USB the port is `/dev/ttyACM0` (or the next number) on Linux and `/dev/cu.usbmodem...` on macOS. The radio's
  USB ID is 1FC9:0094.
- Use the same frequency for receive and transmit, inside the radio's bands ([Radio reference](23-radios.md)).
- The radio uses timeslot 2 only: enable network slot 2 and disable slot 1.
- The baud rate is ignored on USB. 115200 works.
- Transmit power: with `RFLevel` in `[Modem]` left at 100 (the default), the radio transmits at the power set on the
  radio before the hotspot starts. A lower `RFLevel` picks a power step instead: 0 is the lowest step, and the steps
  spread evenly up to 99 %.
- Leave the other modes (D-Star, YSF, P25, NXDN, POCSAG, FM) off unless a section below says the radio has them. The
  radio refuses the others. POCSAG is accepted but never
  transmitted.

On Pi-Star style images, choose a USB MMDVM modem on the radio's serial port and the settings above.

The radio reports itself to the host as "RadioFoundry", the radio model (for example "RadioFoundry XR-100UV")
and the firmware version.

## M17

Radios that have M17 can also be an M17 hotspot ([feature matrix](../feature-matrix.md): built with
`CONFIG_HOTSPOT_M17`). The radio sends the host's M17 frames on air and passes what it hears to the host; the host
codes and decodes everything, so the radio's own M17 voice settings play no part. This needs an MMDVMHost with M17
(the M17 Project's MMDVMHost) and its M17 gateway. The same code was tested on air with them on one radio in Henri
Lavikainen OH6HL's fork: a local parrot, a reflector's echo and info services, a reflector link.

For an M17 hotspot, turn DMR off and M17 on. The parts of `MMDVM.ini` that differ from the DMR set-up above:

```
[DMR]
Enable=0

[DMR Network]
Enable=0

[M17]
Enable=1
CAN=0
TXHang=5

[M17 Network]
Enable=1
LocalAddress=127.0.0.1
LocalPort=17011
GatewayAddress=127.0.0.1
GatewayPort=17010
```

- `CAN` is the channel access number radios nearby use (0-15). The host checks it, not the radio: calls with
  another CAN are not passed to the network, and the host sends its own CAN to the radios.
- `TXHang` and `[Modem] M17TXLevel` are accepted and not used: the radio unkeys when it has nothing more to send,
  and M17's deviation is fixed.
- `[M17 Network]` points at the M17 gateway (its default ports shown). Set the reflector in the gateway.
- The host's log should show `M17` among the modes (`Modes: ... M17 ...`). If it says "M17 enabled in the host but not
  in the modem firmware", the radio's image has no M17 hotspot.
- With DMR and M17 both enabled the radio listens for DMR while idle. M17 calls from the network still go out, and
  for a few seconds after one the radio hears M17, but an M17 call from a radio nearby is not heard while the hotspot
  waits on DMR. Turn DMR off for an M17 hotspot.
- MMDVM SFR is off while M17 is enabled: the host reads the M17 space in the status bytes where the SFR puts its
  own, so the two can't run together. With `Duplex=1` and RX = TX, a set-up with M17 enabled gets a simplex hotspot.

The radio reports its name, the model and the firmware version as before, followed by " M17 v1.6.0".
That text is what an M17 host looks for to use M17; it is not the radio's version.

## NXDN

Radios that have NXDN can also be an NXDN hotspot ([feature matrix](../feature-matrix.md): built with
`CONFIG_HOTSPOT_NXDN`). The radio sends the host's NXDN frames on air and passes what it hears to the host; the host
codes and decodes everything. It speaks NXDN48 (4800 bit/s, 6.25 kHz), the rate MMDVMHost uses. Any MMDVMHost with
NXDN works, with NXDNGateway for the network. This is tested on the host only so far, not on air.

For an NXDN hotspot, turn DMR off and NXDN on. The parts of `MMDVM.ini` that differ from the DMR set-up above:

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

- `RAN` is the radio access number of the radios nearby (0-63). The host checks it, not the radio.
- `TXHang` and `[Modem] NXDNTXLevel` are accepted and not used: the radio unkeys a short time after the host's last
  frame, and NXDN's deviation is fixed.
- `[NXDN Network]` points at NXDNGateway (its default ports shown). Set the reflector in the gateway.
- With DMR and NXDN both enabled the radio listens for DMR while idle, as with M17. Turn DMR off for an NXDN hotspot.
- MMDVM SFR still works with NXDN enabled.

## YSF

Radios that have YSF can also be a YSF (System Fusion) hotspot ([feature matrix](../feature-matrix.md): built with
`CONFIG_HOTSPOT_YSF`). The radio sends the host's YSF frames on air and passes what it hears to the host; the host
codes and decodes everything. Any MMDVMHost with System Fusion works, with YSFGateway for the network. This is tested
on the host only so far, not on air.

For a YSF hotspot, turn DMR off and System Fusion on. The parts of `MMDVM.ini` that differ from the DMR set-up above:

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

- `LowDeviation=1` halves the deviation, for radios set up for a low-deviation hotspot. Leave it at 0 otherwise.
- `TXHang` and `[Modem] YSFTXLevel` are accepted and not used: the radio unkeys right after a call's last frame, or a
  short time after the host's last frame when the call's end is missing.
- `[System Fusion Network]` points at YSFGateway (its default ports shown). Set the reflector and DG-ID in the gateway.
- With DMR and YSF both enabled the radio listens for DMR while idle, as with M17. Turn DMR off for a YSF hotspot.
- MMDVM SFR still works with YSF enabled.

## Starting

The radio enters hotspot mode by itself when the host opens the port and sends its first MMDVM request. The screen
changes to the hotspot screen.

<img src="../ux/screens/160x120i5/hotspot.png" width="200" alt="The hotspot screen">

The hotspot screen shows:

- the state: STARTING, READY, RX RF while a radio nearby talks, TX NET while a network call goes out, COOLING
  during the transmit guard's cool-down. Beside it, while nothing is on the air, how long ago the last call ended
  ("12s ago");
- the current or last call, in a larger font: its source ("RF" or "Net"), the caller and the talkgroup. When the line
  is too long for the screen, the source goes first, then the destination; the caller always shows;
- one line with the frequency, the color code and the power the hotspot transmits at;
- under "Earlier", the calls before the last one with their age ("57s", "3m"), as many as the screen has room for (up
  to four).
  The list is kept until the radio is switched off.

<img src="../ux/screens/160x128/hotspot_calls.png" width="200" alt="The hotspot screen after a few calls">

As an M17 hotspot the screen shows M17 instead of DMR:

<img src="../ux/screens/160x120i5/hotspot_m17.png" width="200" alt="The hotspot screen as an M17 hotspot">

- M17 as the mode, in the status bar on screens tall enough to show it;
- "CAN" and the channel access number of the last M17 call instead of the color code. The host doesn't tell the radio
  its CAN, so the radio reads it from each call; it appears after the first call;
- the last M17 call: "RF" or "Net", the caller's call sign, an arrow and the destination ("@ALL" for everyone). A call
  the radio joined late, without its first frame, doesn't change it.

The color code the host sends in an M17-only set-up is its `[DMR] ColorCode` (1 unless set), unused while DMR is off.

As an NXDN hotspot the screen shows NXDN the same way:

<img src="../ux/screens/160x120i5/hotspot_nxdn.png" width="200" alt="The hotspot screen as an NXDN hotspot">

- NXDN as the mode, in the status bar on screens tall enough to show it;
- "RAN" and the radio access number of the last NXDN call instead of the color code, after the first call;
- the last NXDN call: "RF" or "Net", the caller's unit ID, an arrow and the group or unit called. A call the radio
  joined late shows when it ends.

As a YSF hotspot the screen shows YSF the same way:

<img src="../ux/screens/160x120i5/hotspot_ysf.png" width="200" alt="The hotspot screen as a YSF hotspot">

- YSF as the mode, in the status bar on screens tall enough to show it;
- "DG-ID" and the DG-ID of the last YSF call instead of the color code, after the first call;
- the last YSF call: "RF" or "Net", the caller's call sign, an arrow and the call sign called ("ALL" for everyone). A
  call the radio joined late shows when it ends.

**OK**, **6** (Tools), **9** (More), **5** (Hotspot) shows how to start hotspot mode. While it runs, the page has a "Stop hotspot"
row.

## While in hotspot mode

- **\*** switches between the hotspot screen and the diagnostics page.
- **PTT** doesn't transmit ("Hotspot mode: PTT off").
- **OK** asks first: "OK again to stop". A second **OK** while the question shows stops the hotspot.
- Any other key shows "Hotspot on: OK stops it".
- If the host asks for a CW ID, the radio sends it in Morse on FM on the hotspot frequency, then returns to DMR. The
  Morse is 20 words per minute at 800 Hz.

## Stopping

The radio leaves hotspot mode and returns to its channel when:

- you press **OK** twice, or hold **Back** ("Hotspot stopped");
- the host closes the port, or the USB cable is unplugged;
- the host sends nothing for 20 s.

To stop the radio from entering hotspot mode at all, turn **Settings > Connections > Hotspot allowed** off.

## MMDVM SFR (single frequency repeater)

In MMDVM SFR the hotspot repeats a call heard on timeslot 1 on timeslot 2 of the same frequency. It also sends the
call to the network. Radios nearby in direct mode hear both. It isn't on every radio ([Radio reference](23-radios.md)).

The host turns MMDVM SFR on by running duplex with the receive and transmit frequencies equal (`Duplex=1`,
`RXFrequency` = `TXFrequency`). Setting `Duplex=0` or different frequencies turns it off.

The repeat timing measured on air is in the [Radio reference](23-radios.md).
## Standalone SFR

Experimental: calls through a standalone SFR don't come through reliably yet, between some radios not at all. What
fails, on which radio, and the workarounds are in [Known issues by radio](../spec/sfr.md#6-known-issues-by-radio).

A channel can be a single frequency repeater, or a radio using one, without a host. Set the channel's SFR role in the
Codeplug Editor. The channel must have one frequency (receive = transmit).

The VFO can take a role too, with no codeplug change. In the DMR VFO open **Tools > Single-freq repeater**: **Role**
steps through Off, User, User (ERDM), Repeater and Repeater (ERDM style); **Inbound slot** switches TS1 and TS2. The
VFO keeps its role, also after power off. It works only in DMR with one frequency: with a TX offset the page says the
role is off. The VFO's color code is the repeater's on both slots. **Copy to VFO** brings a channel's role along.

| Role | What the radio does |
|---|---|
| Repeater (Rpt, Rpt Moto) | Repeats every call heard on the inbound slot on the other slot, 90 ms later. PTT is off ("Repeater channel"). The radio shows receiving while it repeats; the red LED lights while it sends. It stays an ordinary channel while transmit is inhibited, the battery is critical or a scan or dual watch runs, and repeats again once that clears. **Settings > Talk & listen > SFR CW ID** makes it send its callsign in Morse every 5 to 30 minutes, after traffic |
| User (User, ERDM) | Talks on the inbound slot, in step with the repeater. Plays the repeater's copy of a call. **Settings > Talk & listen > SFR receive** can also take the talker's own copy: the first to arrive, or both, with each damaged frame taken from the other copy (Dual-path RX) |

All radios on the frequency must use the same inbound slot. A user with inbound slot 2 listens on slot 1, so it still
hears a user set to inbound slot 1: two set-ups can't share a frequency. There is no CACH on an SFR: users follow the
repeater's slot sync. **Tools > Single-freq repeater** shows the channel's role, its slots and what the repeater is
doing. Details are in [docs/spec/sfr.md](../spec/sfr.md).

## Two radios as a duplex repeater

Experimental: two radios, each on its own port of one computer, act as one full duplex repeater. One receives, the
other transmits. Both need split duplex in their image. The [feature matrix](../feature-matrix.md) shows which radios offer it. The computer runs
`tools/split_duplex_host.py`. If the host drops part of a voice superframe, the transmitter keeps the last complete
link control message instead of combining fragments across the gap. The slot numbering is still being checked on
the bench. Details are in
[docs/spec/split-duplex.md](../spec/split-duplex.md).
