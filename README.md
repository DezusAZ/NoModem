<div align="center">

# NoModem — AIPI Lite handheld edition

**A pocket LTE cell scanner with an on-screen menu, running on a $5 ESP32-S3 — no computer, no SIM.**

![board](https://img.shields.io/badge/board-AIPI_Lite-orange)
![chip](https://img.shields.io/badge/chip-ESP32--S3-blue)
![framework](https://img.shields.io/badge/ESP--IDF-6.1.1-blue)
![mode](https://img.shields.io/badge/build-receive_only-brightgreen)
![licence](https://img.shields.io/badge/licence-AGPL--3.0-lightgrey)

</div>

> **This is a fork.** All the hard radio and LTE work belongs to
> [**NoModem** by jonathanmuller](https://github.com/jonathanmuller/NoModem), which turns a bare ESP32-S3's
> Wi-Fi radio into a software-defined LTE receiver. **This fork adds a handheld, on-screen interface** so you
> can scan for cell towers on the device itself — no serial terminal needed — plus a port to the LilyGo
> T-Embed CC1101. The original project's README is kept at
> [`docs/nomodem-original-readme.md`](docs/nomodem-original-readme.md).

## Quick flash (prebuilt firmware)

Don't want to install the toolchain? Grab a ready-to-flash image from the
[**Releases**](../../releases) page and write it with [esptool](https://github.com/espressif/esptool)
(`pip install esptool`). One command, flashed at offset `0x0`:

```sh
# AIPI Lite
python -m esptool --chip esp32s3 -p /dev/ttyACM0 write-flash 0x0 aipi_scan-merged.bin

# LilyGo T-Embed CC1101
python -m esptool --chip esp32s3 -p /dev/ttyACM0 write-flash 0x0 tembed_scan-merged.bin
```

Each `-merged.bin` already contains the bootloader, partition table, and app. The port is usually
`/dev/ttyACM0` on Linux or a `COMx` on Windows. To build from source instead, see the sections below.

## What this fork adds

The original NoModem is driven by typed commands over USB. This fork puts the whole scanner **on the AIPI
Lite's screen**, driven by its two buttons:

- **On-screen menu UI** on the 128×128 display — pick what to do with the buttons, nothing to type.
- **Live cell list & lock screen** — towers appear as they're found (band, PCI, SNR bar, network), and you
  can lock onto one and watch its signal.
- **GPS-free site survey** — tag each spot as a numbered point and auto-save every scan to a **CSV log on
  the onboard flash**; export it later over USB.
- **Signal meter (proof-of-reception)** — a live dBFS reading so you can *see* the radio hearing RF (point
  it at Wi-Fi and watch it move), even where no cell is decodable.
- **Battery gauge** with a charging indicator in the status bar.
- **USB console extras** on top of the original shell: `rf`, `sweep`, `hw`, `heap`, `shot` (screenshot).
- **Receive only** — no transmit code is linked into the image (verified after every build).
- **`apps/tembed_scan`** — the same UI ported to the LilyGo T-Embed CC1101 (320×170 LCD, rotary encoder).

## The menu

| Item | What it does |
|---|---|
| **Scan a band** | Sweep one reachable LTE band and list the cells found |
| **Full scan** | Sweep every band the radio reaches (1840–2780 MHz) |
| **Site survey** | Scan numbered points and auto-save results to the flash CSV log |
| **Results** | Browse the cells from the last scan |
| **Live lock** | Lock onto a cell and watch its live signal |
| **Signal meter** | Live RF power (dBFS) — proof the antenna/RF chain is receiving |
| **Self-test** | Run the built-in DSP self-check |
| **Settings** | Backlight, LED, idle dimming |
| **Power off** | Latch the board off |

### Controls

- **Right, short press** — next
- **Right, long press** — previous
- **Left, short press** — select
- **Left, long press** — back
- **Left, hold 3 s** — power off

## Flash it to your AIPI Lite

### You need

- An **AIPI Lite** (ESP32-S3) and a USB-C **data** cable (not charge-only).
- **ESP-IDF v6.1.1** installed ([Espressif's get-started guide](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32s3/get-started/)).
- About 2 GB of disk for the toolchain.

### Build & flash

```sh
# 1. Activate ESP-IDF 6.1.1 in your shell
. /path/to/esp-idf/export.sh

# 2. Build the handheld app for the ESP32-S3
cd apps/aipi_scan
idf.py set-target esp32s3
idf.py build

# 3. Flash (the AIPI shows up as a native USB-JTAG port, usually /dev/ttyACM0)
idf.py -p /dev/ttyACM0 flash monitor
```

First time, or to start clean: `idf.py -p /dev/ttyACM0 erase-flash` before the flash step.

### First run

The board boots straight into the menu. Pick **Signal meter** and point it at Wi-Fi (2437 MHz) to confirm
it's receiving, then try **Full scan** — near a window or outdoors, aimed at the high bands (the radio only
reaches ~1840–2780 MHz, so it hears high-band LTE like B1/B2/B7, not low-band 700/800 MHz towers).

## Also runs on: LilyGo T-Embed CC1101

The same handheld scanner is ported to the **LilyGo T-Embed CC1101** (`apps/tembed_scan`). It's a nicer
platform for this in one important way: its ESP32-S3 is a **WROOM-1U**, so the radio NoModem uses is on an
**external (U.FL) antenna** instead of a PCB trace — which the original NoModem notes is what lets you hear
more towers.

What's different from the AIPI build:

- **320×170 colour LCD** (ST7789) — more room, so the cell list and meter aren't cramped.
- **Rotary encoder + side button** instead of two buttons.
- **Real battery gauge** over I²C (fuel gauge + charger), not an ADC estimate.
- Everything else — the menu, scanning, site survey, signal meter, logging — is identical.

### Controls (T-Embed)

- **Turn the encoder** — move through a list
- **Press the encoder** — select / open
- **Side button** — back
- **Hold** — power off

### Build & flash (T-Embed)

```sh
. /path/to/esp-idf/export.sh
cd apps/tembed_scan
idf.py set-target esp32s3        # picks up the T-Embed's 16 MB flash + octal PSRAM
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

> **Reality check:** the T-Embed runs the exact same receiver as the AIPI, so whether it *finds* a cell
> still depends on a reachable high-band tower and a decent antenna — put it near a window or outdoors. The
> external-antenna connector gives it the best chance, but it can't reach the low-band (700/800 MHz) towers
> that the ESP32's radio simply can't tune.

## Credit & licence

Forked from [**jonathanmuller/NoModem**](https://github.com/jonathanmuller/NoModem) — the radio, the LTE
decoding, and the crystal calibration are all theirs. Licensed under **AGPL-3.0**; the original `LICENSE`
and README are preserved. If you distribute a build, distribute the source with it (AGPL).
