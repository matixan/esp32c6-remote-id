# ESP32-C6 Remote ID scanner (esp_hosted slave)

An [esp_hosted](https://github.com/espressif/esp_hosted) **slave** firmware for the
ESP32-C6 that, on top of the normal Wi-Fi/Bluetooth co-processor job, listens for
**drone Remote ID** broadcasts and forwards them to its host over the existing
SDIO link. The host (an ESP32-P4 running the esp_hosted master) decodes them and
shows the drones on a screen.

Remote ID is the EU/US "licence plate for drones" (ASTM F3411 / ASD-STAN
prEN 4709-002): a drone broadcasts its id, position, operator location and status
over Wi-Fi and Bluetooth. This firmware hears those broadcasts and hands the raw
messages to the host; it never transmits anything of its own.

## What it hears

| Radio | How |
|---|---|
| Wi-Fi beacon | promiscuous management frames on the channel the station is on; vendor element OUI `FA:0B:BC`, type `0x0D` |
| Wi-Fi NAN | NAN service discovery frame to `51:6F:9A:01:00:00` |
| BLE 4 (legacy) | passive scan, service data `0xFFFA`, app code `0x0D` |
| BLE 5 (long range) | extended/coded-PHY scan, same service data |

The station keeps a single Wi-Fi channel, so a drone on another channel is heard
over BLE only. Running NimBLE on the C6 means esp_hosted's Bluetooth-over-SDIO is
turned off (`CONFIG_ESP_HOSTED_CP_BT=n`); the host does its own thing with the pads.

## The wire (host ⇄ C6)

esp_hosted **custom data** (peer data transfer), message ids `0x524944xx`
(`main/rid/rid_wire.h`, shared verbatim with the host):

- `HELLO` → `HELLO_ACK` — the host asks, the C6 answers with the wire version, its
  scanner revision (`RID_DESK_REV`), and whether Wi-Fi and BLE came up.
- `SCAN` — 1 byte: start or stop listening. The C6 is silent until the host opens
  its drone screen.
- `FRAME` — one heard broadcast: a 12-byte header (source, the sender's MAC, RSSI,
  channel, the pack counter, the message count) then up to nine raw 25-byte ODID
  messages. The host decodes them; the C6 only parses and queues.

A single message of type `0xF` (a nested pack) is dropped at the source, so a
malformed broadcast can never make the host decode past a 25-byte buffer.

## Build & flash

ESP-IDF 5.5 (the esp_hosted 2.12.13 slave baseline). From this directory:

```sh
idf.py set-target esp32c6
idf.py build
idf.py -p /dev/ttyUSB0 flash          # the C6's UART
```

`PROJECT_VER` is esp_hosted's version plus `-desk<RID_DESK_REV>`
(`2.12.13-desk1`): a host that can update its co-processor flashes a C6 whose
scanner revision is older than the image it carries. Bump `RID_DESK_REV` in
`main/rid/rid_wire.h` with every change to `main/desk_rid.c` or the wire.

## What is ours vs upstream

This is Espressif's esp_hosted **slave** example (v2.12.13, Apache-2.0,
`README.esp-hosted.md`) with:

- `main/desk_rid.c` — the Remote ID scanner (Wi-Fi promiscuous + NimBLE ext scan,
  the HELLO/SCAN/FRAME handlers).
- `main/rid/rid_wire.{c,h}` — the frame format and the ODID parsers (shared with
  the host).
- one call to `desk_rid_init()` in `main/esp_hosted_coprocessor.c`.
- `sdkconfig.defaults.esp32c6` — NimBLE with extended advertising and observer
  roles on, esp_hosted's BT-over-SDIO off.

The host side (the ESP32-P4 decoder and the screen) is not in this repo; it lives
in the Claude Desk project.

## Licence

Apache-2.0 (`LICENSE`), matching the esp_hosted baseline. Bundled `protobuf-c`
keeps its own licence under `main/common/protobuf-c/`.
