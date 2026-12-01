# Hourly e-paper frame from R2

Arduino firmware for the **Seeed XIAO ePaper Display Board EE02** and
**T133A01 13.3-inch Spectra 6 panel**. It checks a Cloudflare R2 image
about once an hour and skips the panel refresh when R2 reports no change.

## Setup

1. Install **esp32 by Espressif Systems** in Arduino IDE. The local
   toolchain uses version **3.3.12**.
2. Install [Seeed_GFX2](https://github.com/Seeed-Studio/Seeed_GFX2) in
   your Arduino sketchbook’s `libraries` folder and restart Arduino IDE.
3. Copy `config.example.h` to `config.h`. Set your 2.4 GHz Wi-Fi
   credentials and replace `IMAGE_URL` with the direct HTTPS URL of
   your R2 object. Keep `config.h` out of Git.
4. Open `eink.ino`. Select **XIAO_ESP32S3**, set **PSRAM** to
   **OPI PSRAM**, and enable **USB CDC On Boot** for USB serial logs.
   Select the board’s port and upload.
5. Open Serial Monitor at **115200 baud**. A successful update prints
   `Refresh complete.` followed by `Sleeping for ... seconds`.

## Image format

Upload a headerless **1200 × 1600 portrait** image of exactly
**960,000 bytes**. Each byte holds two 4-bit pixels, with the left
pixel in the high nibble.

| Nibble | Color |
| --- | --- |
| 0 | Black |
| 1 | White |
| 2 | Yellow |
| 3 | Red |
| 5 | Blue |
| 6 | Green |

The sketch validates these codes and translates them to the Seeed_GFX2
palette. It does not decode PNG or JPEG. If the mounted image is upside
down, set `ROTATE_180 = true` in `config.h`.

## Refresh and sleep

On each wake, the board checks R2 over HTTPS. If it has an ETag from
the last successful refresh, it sends `If-None-Match`. An HTTP `304`
skips the refresh; an HTTP `200` must contain a complete, valid frame
before the display is updated. The client does not follow redirects.

Download failures leave the existing picture alone. A failed panel
refresh can interrupt the picture, so the firmware clears the saved
ETag and retries on the next wake.

The panel powers down before deep sleep. `REFRESH_SECONDS` defaults
to `3600`, measured approximately from one wake to the next, not
aligned to the clock hour.

## Hardware check

After the first successful refresh, leave the R2 object unchanged and
look for `Image unchanged; skipping refresh.` on a later wake. Repeat
on battery with USB disconnected. A USB power bank that shuts off at
low current will prevent the board from waking.
