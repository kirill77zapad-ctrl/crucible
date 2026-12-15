<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright (c) 2026 David Behnke -->
---
title: Network
group: Data and tools
order: 30
requires: DMR_IP_GATEWAY
summary: Connect the radio to a computer as a network device, and use its web page and services.
---
The radio can connect to a computer as a network device. The computer can then use services on the radio. Crucible
has the network features of RadioFoundry, but it does not test them on each radio.
<!-- spec: docs/spec/usb-network.md -->
<!-- spec: docs/spec/tcp-services.md -->

The radio gets an address from its DMR ID: 12.x.y.z. The computer gets 13.x.y.z. The services answer only through
the cable, not on the air. Keep an antenna or a dummy load on the radio. A packet to another radio goes on the air.

## IP over DMR

**Settings > Connections > Data services > IP gateway** sets the DMR ID of a gateway radio. The default is **Off**.
This feature has host tests only.

## USB network mode
<!-- requires: USB_NETWORK USB_SERIAL_REQUEST -->

1. Push **OK**, **6**, **9** and **3** to open **USB network**.
2. Select **Switch USB to network**.

The computer uses its own driver. To return, select **Switch USB to serial**, or start the radio again. **Settings
> Connections > USB network at start** starts the radio in network mode.

The Crucible site and the **Codeplug** page can set the radio back to serial mode. If your browser cannot do this, the
page opens the web page of the radio. Click the button there.

## Network through the programming cable
<!-- requires: NET_PPP -->

On Linux or macOS, start PPP on the computer:

```
sudo tools/rfoundry_ppp.sh /dev/ttyUSB0
```

The radio uses the same addresses. The speed is about 10 KB/s. Use `--stop` to stop.
<!-- spec: docs/spec/ppp.md -->

## The web page of the radio
<!-- requires: NET_HTTP -->

Open `http://` and the address of the radio in a browser. The page shows the screen, the channel and the signal.

### Control from the web page
<!-- requires: NET_WEBCTL -->

On this radio, the page also has the keys of the radio. Click the keys, or use the keyboard. Only the computer at the
cable can push keys. A program on that computer can use the same connection, at `/ws`.

## KISS
<!-- requires: NET_KISS -->

APRS programs connect to TCP port 8001 for KISS over TCP. Set **Tools > APRS > KISS on USB** to on first.

## APRS-IS
<!-- requires: NET_APRSIS -->

The radio can send to APRS-IS through the computer. The computer must give the radio a route to the internet. This
is off until you give a server address.

## rigctl
<!-- requires: NET_RIGCTL -->

Programs that use Hamlib connect to TCP port 4532. They read and set the frequency, read the S meter and control
**PTT**. A transmission from the computer stops after 3 minutes.

## The name of the radio
<!-- requires: MDNS -->

The radio has a name on the network: `rfoundry-` and its DMR ID, then `.local`. Use this name in place of the
address.
<!-- spec: docs/spec/mdns.md -->

## TFTP
<!-- requires: TFTP TFTP_IDDB -->

TFTP reads and writes the channel file and the DMR ID database:

```
curl tftp://ADDRESS/codeplug.bin -o radio.bin
```

The radio examines a file before it writes it. If a transfer stops, the radio keeps its old data.
<!-- spec: docs/spec/tftp.md -->

## SNMP
<!-- requires: SNMP -->

The radio answers SNMP v2c on UDP port 161, with the community `public`. It sends traps to the computer on port 162.

The radio does not answer SNMP requests that come over the air. Each answer is a transmission. To let other radios
read the radio over the air, set the flag `rf_on` with `tools/rfoundry_debug.py snmp set flags rf_on`. This command
sets all the SNMP flags, so give each flag that you want on.
<!-- spec: docs/spec/snmp.md -->

## Control station
<!-- requires: DMR_CONTROL_STATION -->

Dispatch programs use the radio as a control station. Set **Settings > Connections > PC answers data** to on.
**Settings > Connections > USB address** sets the addresses.
