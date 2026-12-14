# Hardware and bring-up

Waveshare documents a 320 × 480 IPS panel with an ST7796S SPI controller and GT911 I²C touch over the 13-pin GH1.25 connector. The bench panel has the pin 1 marker beside `TP_RST`, with `GND` (pin 12) and `VCC` (pin 13) at the pogo-pin end. The PCB revision and harness continuity still need verification. The supplied Waveshare ESP32 example targets the S3. [Waveshare specifications](https://www.waveshare.com/wiki/3.5inch_RPi_LCD_%28F%29)

**Power discrepancy.** The product pinout and schematic specify 5 V at VCC and show an onboard 3.3 V regulator and backlight transistor. The S3 wiring example lists 3.3 V for VCC. Match the received PCB to the schematic before energizing it. Verify the 5 V rail capacity, shared ground, GPIO levels and I²C pull-ups to 3.3 V. Use a single compatible power arrangement with protection against backfeed. [Product](https://www.waveshare.com/product/3.5inch-rpi-lcd-f.htm) · [Wiki](https://www.waveshare.com/wiki/3.5inch_RPi_LCD_%28F%29) · [Schematic](https://files.waveshare.com/wiki/3.5inch%20RPi%20LCD%20%28F%29/3.5inch_RPi_LCD_%28F%29.pdf)

The GH1.25 harness plugs into the empty white socket beside the two flat-flex connectors. In the manufacturer's rear view, pin 1 (`TP_RST`) is at the end nearest the square copper area and pin 13 (`VCC`) is at the end nearest the pogo pins. Match these landmarks to the actual PCB with all power disconnected. [Waveshare connector view](https://www.waveshare.com/wiki/File:3.5inch-RPi-LCD-F-details-11.jpg)

Verify continuity through the harness. On the Waveshare schematic, connector P1 pin 12 shares ground with pogo pad H3 and pin 13 feeds regulator U3 at VIN. Use those two references to verify the power leads on the matching PCB, then match the remaining wires by pin number. The pogo pins are the Raspberry Pi interface.

## Classic ESP32 wiring

Signal names and order come from Waveshare. The GPIO numbers match the [OpsGlyph display configuration](../firmware/src/main.cpp) for a classic ESP32 DevKit. Locate those GPIO numbers on the actual board silkscreen before connecting the leads.

![Waveshare GH1.25 to ESP32 wiring, with a separate display supply and common ground](waveshare-esp32-wiring.svg)

For bench testing with the serial console, power the ESP32 over USB. After matching the panel PCB to the schematic, connect a regulated 5 V display supply directly to pin 13. Join supply negative, pin 12 and ESP32 GND. Connect the supply positive only to display VCC. Disconnect USB and display power before moving any wire.

| Pin | Signal | Connection |
|---:|---|---|
| 1 | TP_RST | GPIO32 |
| 2 | TP_INT | GPIO33 |
| 3 | TP_SCL | GPIO22 |
| 4 | TP_SDA | GPIO21 |
| 5 | LCD_BL | GPIO25, logic-level control |
| 6 | LCD_RST | GPIO26 |
| 7 | LCD_DC | GPIO27 |
| 8 | LCD_CS | GPIO13 |
| 9 | SCLK | GPIO18 |
| 10 | MOSI | GPIO23 |
| 11 | MISO | Optional GPIO19 for readback. Leave open for the first display test. |
| 12 | GND | ESP32 GND and display supply negative |
| 13 | VCC | Regulated 5 V display supply after verifying the PCB revision |

The bench also ran from Pi USB with the panel powered from ESP32 VIN. Undervoltage occurred during bring-up. Verify the supply and measure the rail under load before using a shared power source.

Avoid the WROOM flash pins GPIO6–11 and classic boot-strapping pins GPIO0/2/5/12/15. Inspect cable continuity and pogo pins with power disconnected. GT911 reset/address selection uses INT and RST, with 7-bit addresses 0x5D and 0x14 and a documented I²C ceiling of 400 kHz. Bring it up at 100 kHz. [ESP32 schematic checklist](https://docs.espressif.com/projects/esp-hardware-design-guidelines/en/latest/esp32/schematic-checklist.html) · [GT911 datasheet](https://files.waveshare.com/wiki/common/GT911_EN_Datasheet.pdf)

## Ordered checks

1. **ESP32 alone over USB.** Identify the serial device for the attached board, inspect module markings and run the pinned esptool command below. It enters the bootloader, reads JEDEC identity/capacity and resets the board. Record chip, revision and flash capacity. Omit the MAC and serial identifiers from evidence.
2. **LCD.** With the verified cable and matching firmware, open the 115200 baud monitor and send `r` if needed. Check the red, green and blue screens, orientation, legibility and the white landscape grid. Start at 10 MHz SPI. Record panel settings, board revision and any required inversion/BGR changes.
3. **GT911.** Send `t` and check all nine points, including corners, with the LCD active. Record mapped coordinates and rotation. LovyanGFX tries 0x14 and 0x5D and does not expose the product ID. Use a separate I²C check at the first controlled bench session to confirm identity and actual address. Include press, drag and release when validating the touch path.
4. **Shared LVGL view.** On an unprovisioned bench board, send `d` over the 115200 baud monitor to open the interactive **DEMO** with **Local replay**. Send `d` again for each step from healthy to incident to recovered and back to healthy. Each observation stays on screen until the next command. Use the touch tabs to inspect Pulse, Infra, Delivery and Events at each step. An active network poller refuses `d`. Send `l` to leave DEMO for the normal LVGL view, which waits for a snapshot on an unprovisioned board. The next `d` starts healthy. Restart the board to return to the RGB and nine-point diagnostics. Use `m` for free/minimum/largest block of internal heap, free stack high-water mark in bytes and flush timings. Measure the foreground response on at least 30 touches and one full-screen refresh. Target p95 ≤ 100 ms touch-to-visible response, steady free internal heap ≥ 40 KiB and largest contiguous block ≥ 24 KiB. Track the application flash margin (≥ 15%).
5. **Wi-Fi and TLS.** The configured firmware can poll over Wi-Fi while the display is absent, with results on the serial console. `NETWORK state=updated` includes the number of decoded projects. The `m` diagnostic includes the network worker's stack high-water mark (`net_stack_bytes`). On an approved local test network, compare the pre/post handshake heap, hostname and CA success/failure, and link recovery. Keep watchdog and TLS checks enabled. Record the board, exact versions, payload and sample count.

The ESP32 retries once immediately if reading an HTTP 200 body times out (`body-timeout`) or ends early (`body-incomplete`). With a previously accepted ETag, a failed connection, header send, lost connection or read timeout can also trigger this retry (`connection`). The client requests a full snapshot while the previous observation continues to age. The serial monitor reports `NETWORK retry=1 reason=…` followed by the final result. A failed retry marks the link offline and resumes normal backoff. HTTP error statuses, oversized bodies (`body-too-large`) and invalid snapshots skip the immediate retry.

Set `SERIAL_PORT` to the USB serial device you identified. After the matching firmware is installed, run `./scripts/provision --port "$SERIAL_PORT"` to enter the test network, CA and paired device credentials over USB. The tool checks the firmware identity before sending configuration. It updates one record in the OpsGlyph NVS namespace. Restart the board after it confirms the write. NVS protects the provisioning record from interrupted writes. Physical access to flash can expose the stored values.

Once the pinned firmware build has resolved packages, run its esptool binary. Set the port to the observed device.

```sh
.build/platformio/packages/tool-esptool/esptool \
  --chip esp32 --port "$SERIAL_PORT" --after hard-reset flash-id
```

If the USB transport fails, check whether the device enumerates with a data-capable cable and direct port. If detection succeeds and bootloader entry fails, hold BOOT while resetting via EN according to the actual DevKit guide. Preserve any existing firmware before an authorized first upload when its contents matter. Restore a known-good image over USB for recovery and retain the image and flash layout together.

## Backlight without a picture

Pause endurance testing. Record whether the red, green and blue fills, the grid and the first view are visible at the next approved start. The [boot sequence](../firmware/src/main.cpp) draws the colors and grid before starting LVGL or the network. The backlight has a separate control line. SPI readback is disabled, so a completed flush or a successful HTTPS poll cannot confirm the picture.

If even the colors are absent, check the panel revision, supply and 13-pin connector first. With all power disconnected, compare the harness with the [classic wiring table](#classic-esp32-wiring), especially LCD_CS on GPIO13, LCD_RST on GPIO26, LCD_DC on GPIO27, SCLK on GPIO18 and MOSI on GPIO23. Record the panel rail under load on a verified bench before resuming qualification. If the grid appears but the first view fails, record the last readable stage and compare it with startup and allocation diagnostics. An unprovisioned terminal normally stays on the grid.

Opening the serial port can reset the board. Get approval for that step separately. The `r` and `t` commands are only available before LVGL starts. Keep the installed image and pairing intact while isolating the fault.

## Device controls

Open the gear beside **DEMO**, **LIVE** or **--** in the top right of any LVGL screen. On an unprovisioned board the startup grid still waits for the serial command `l` or `d`. **Back** returns to the previous section. If the selected project disappeared while the screen was open, the terminal returns to Projects.

**Device** identifies the terminal build and shows uptime, free internal heap and the selected project or system health. The header keeps the link and age of the same view. A retained snapshot reports **Unknown** health when disconnected. Separate messages indicate missing configuration, Wi-Fi association failure, an unsynchronized clock or a rejected snapshot. A failed request alone cannot distinguish a network fault from an unavailable service, failed pairing or TLS error.

Tap **Brightness** to cycle through Low, Medium and High, corresponding to backlight settings 80, 120 and 160. High remains the initial setting. **Quiet** halves the selected value and leaves incidents and polling unchanged. The ESP32 writes one display preference byte under `opsglyph/display_v1` after one second without further changes. A failed write or readback shows a warning. Pairing data uses a separate key.

The desktop simulator previews these controls for the current process and displays the free LVGL pool. Physical brightness, restart persistence and readability at the lowest setting still need panel verification.

## Bench results

The classic ESP32-D0WD-V3 rev. 3.1 with 4 MiB of flash drove the ST7796S LCD in landscape at 10 MHz SPI. The board passed all nine GT911 touch targets. The operator navigated between the four LVGL views and observed the healthy, incident and recovered states in local DEMO. With a Raspberry Pi 3B running the Home Assistant 0.4.0 app, the paired ESP32 also received LIVE snapshots over Wi-Fi and authenticated HTTPS, including conditional responses.

| Measurement | Observed on this bench |
|---|---|
| Local DEMO, 101 accumulated partial flushes | 15.126 ms mean, 25.231 ms maximum |
| LIVE, one paired terminal and one approved HTTPS source | 72 successful polls in the first 432.8 seconds, with no reported failure or reset |
| Internal memory during the initial LIVE run | Sampled free heap fell to 10,380 bytes and the largest free block to 9,716 bytes, below the 40 KiB and 24 KiB targets |
| Subsequent 0.4.2 LIVE run, 21 polls over 121.83 s | Minimum post-poll free heap 52,696 bytes and largest block 38,900 bytes. The lifetime minimum including TLS activity was 2,792 bytes free. |

The 0.4.3 RC2 endurance trial stopped after intermittent loss of the picture. The same verified RC2 firmware showed both a dark backlit panel and a normal Projects view. The Pi also reported undervoltage. On 12 December 2026 the operator restored the picture with the ESP32 reset button and confirmed that Infra, Delivery and Events retained the selected project and that `< Projects` returned to the list. The cause of the display failure remains undetermined. Neither interrupted interval counts towards endurance. Verify power and repeat the optical checks before restarting qualification. Physical touch-to-visible latency remains open.
