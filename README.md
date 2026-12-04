# Automatic stairs lighting

Zephyr firmware for an ESP32-S3 that lights a staircase when someone walks
on it.

## Hardware

| Part           | Bus  | Pins                               |
|----------------|------|------------------------------------|
| Top VL53L0X    | i2c0 | SDA GPIO8, SCL GPIO9, XSHUT GPIO10 |
| Bottom VL53L0X | i2c1 | SDA GPIO11, SCL GPIO12, XSHUT GPIO13 |
| WS2812 strip   | i2s0 | DATA GPIO48, 12 steps × 51 LEDs (612), RGB order |
| Logs           | USB  | USB Serial/JTAG, `/dev/ttyACM0`    |

The wiring lives in `app.overlay`.

## How it works

* Each sensor first measures the empty distance across the stairs (median
  of 15 readings). That value is the baseline.
* A person is detected when the distance drops below the baseline by a
  margin (`STAIRS_TRIGGER_MARGIN_MM`, smaller for short baselines) for
  `STAIRS_TRIGGER_SAMPLES` readings in a row.
* The baseline follows slow changes in the scene, at most 1 mm per
  reading, so single out-of-range spikes do not move it. If something stays
  in front of a sensor for 60 s, it becomes the new baseline so the light
  does not stay on forever.
* When someone is detected, the steps light up one by one starting at that
  end. If people enter from both ends, two waves start. The light stays on
  while motion continues, plus `STAIRS_HOLD_MS` (10 s). Then it goes out in
  the direction of travel. Each step fades in and out.
* The strip keeps its state, so data is sent only while brightness is
  changing.
* If one sensor fails, the other keeps working. A sensor that does not
  answer — whether it was missing at boot or stopped responding after
  working — is hardware-reset over its XSHUT line every 2 s (device power
  management: power it down, then re-run the driver's full init) and picked
  up as soon as it responds again, all without rebooting the board. Each
  sensor runs in its own thread, so the two are polled at the same time and
  a sensor stuck in a reset never delays the other. A hardware watchdog
  resets the board only if a sensor thread hangs.

Settings (step count, timings, color, brightness, thresholds) are Kconfig
options in `Kconfig`. Override them in `prj.conf`.

> **Power:** one WS2812 can draw ~60 mA at full white. `prj.conf` sets full
> brightness (`STAIRS_BRIGHTNESS=255`), so the whole strip in warm white
> draws up to ~24 A at 5 V. Size the power supply and wiring for that, or
> lower the brightness. Feed power into the strip at both ends.

## Building and flashing

The Zephyr toolchain (Zephyr v4.2.0, ESP32-S3 SDK) runs in Docker. The
sources stay in this folder and are mounted into the container.

```console
make image      # once
make build
make flash      # PORT=/dev/ttyACM0 by default
make monitor    # logs, Ctrl+] to exit
```

## Solved hardware issues

Both of these were pure signal-integrity problems on the wires, not
firmware. They are kept here because the symptoms are easy to misread and
the fixes are small.

### Top sensor did not respond — weak I2C line (fixed with pull-ups)

The top VL53L0X sits at the end of a ~3 m cable. It answered its address
on the bus (`i2c scan` showed `0x29` on `i2c0`), but every register access
failed, while the bottom sensor returned its data every time:

```
<err> presence: top: sensor not responding (-19), retrying every 2 s
```

An address ACK that works while data transfers fail is the classic sign of
a weak I2C line: the ~3 m cable capacitance against the ESP32 internal
pull-ups (~45 kΩ) is too much, so the rising edges never reach a valid
level in time. The bus already runs at 100 kHz, the lowest rate the ESP32
I2C driver supports, so it cannot be slowed down in firmware.

**Fix: external pull-ups.** 2.2 kΩ from SDA and SCL to 3.3 V, close to the
board (2 kΩ was used here and works). Each sensor is on its **own** bus, so
the pull-ups belong on the pins of the bus that needs them — they do not
help the other bus:

* top sensor — i2c0, SDA GPIO8, SCL GPIO9
* bottom sensor — i2c1, SDA GPIO11, SCL GPIO12

The resistor goes **between** 3.3 V and the line (not a plain jumper, which
would short the line high). No firmware change is needed: the sensor is
picked up within 2 s and the log shows `top: baseline … mm`.

To confirm the fix on the raw bus, build with `CONFIG_I2C_SHELL=y` and read
the model-ID register `0xC0`; a healthy sensor returns `ee aa 10 00` on
both buses:

```
uart:~$ i2c read i2c@60013000 0x29 0xC0 4
00000000: ee aa 10 00
```

If a longer or cleaner run is wanted later, a twisted-pair cable (Cat5e,
SDA+GND in one pair, SCL+GND in another) or a differential PCA9615 extender
at each end are the more robust options, but the pull-ups alone were enough
here.

### Random colored pixels — signal reflections (fixed with a series resistor)

During a fade-in, single LEDs flashed in random colors; once the strip sat
steady it was fine (data is only sent while brightness changes). The
firmware sends the same color to every LED of a step, so this was electrical:
the 3.3 V data edges ring on the wire, and the first WS2812 latches the
wrong bits, which then propagate down the chain.

**Fix: a 330 Ω resistor in series with the data line near the ESP32.** It
damps the reflections and fixed the flicker here.

If it ever returns at full brightness, it is supply sag, not the data line:
add a solid common ground between the strip and the board, a 1000 µF
capacitor across the strip power input, and feed 5 V into the strip at both
ends (and the middle for a long run). A 3.3 → 5 V level shifter (74HCT245 or
74AHCT125) on the data line is the most thorough fix for the logic level,
but the series resistor was enough here.

### Wi-Fi transmit is dead on this board

A SoftAP + web control page was built and then removed, because this board's
Wi-Fi **cannot transmit**. The evidence was consistent across every mode:

| Operation                        | Needs     | Result                         |
|----------------------------------|-----------|--------------------------------|
| Scan for networks                | RX only   | works, strong signal (−52 dBm) |
| Connect as station (WPA2)        | TX (auth) | `STA Auth Error`, reason 2     |
| Host its own SoftAP              | TX (beacon) | never beacons; `send failure -5` |

Receive always worked, transmit never did, in either station or AP mode, and
powering the board from a bench supply instead of the USB-UART bridge changed
nothing. The driver and firmware reported success ("AP enabled"), yet a scanner
30 cm away never saw the AP, and station auth failed although the password was
confirmed correct (read back from the network's own Wi-Fi QR code). RX-fine /
TX-dead across all modes points to a hardware RF fault on this unit — an
unconnected antenna, a bad balun, or a damaged RF front end — not firmware.

Facts worth keeping, verified on the ESP32 Zephyr Wi-Fi driver, for whoever
re-enables Wi-Fi on a working board (e.g. an ESP32-WROOM-32D):

* **The board must be swapped in software too.** WROOM-32D is the classic
  dual-core ESP32, not an S3. Build for `esp32_devkitc/esp32/procpu`, and
  `CONFIG_WIFI_ESP32` depends on `!SMP` (single-core only). The pin map in
  `app.overlay` is S3-specific (e.g. WS2812 on I2S `GPIO48`, the I2C pins);
  classic ESP32 has no GPIO48 and different strapping pins, so the overlay
  needs reworking before anything Wi-Fi.
* **SoftAP needs a second Wi-Fi interface.** The esp32 driver hardcodes
  instance 0 = STA, instance 1 = AP, so a second `espressif,esp32-wifi` DT node
  (`wifi_ap`) is required, plus `CONFIG_WIFI_NM=y` and
  `CONFIG_ESP32_WIFI_AP_STA_MODE=y`. `net_if_get_wifi_sap()` returned the STA
  interface here; bind the AP interface by its device
  (`net_if_lookup_by_dev(DEVICE_DT_GET(DT_NODELABEL(wifi_ap)))`) instead.
* Assign the AP IP and start `net_dhcpv4_server` **after** the
  `NET_EVENT_WIFI_AP_ENABLE_RESULT` event, not before — otherwise the address
  does not stick.
* The HTTP server (`CONFIG_HTTP_SERVER`) needs `CONFIG_ZVFS_EVENTFD_MAX` raised
  (default 1 → ENOMEM at start), a linker fragment creating the
  `http_resource_desc_<service>` ROM section, and `http_server_start()` called
  explicitly (there is no autostart). Wi-Fi also pulls in the `mbedtls` west
  module, which this build does not otherwise fetch.
* For a station on a mixed **WPA/WPA2-Personal** AP, request
  `WIFI_SECURITY_TYPE_PSK`; the driver ignores `params.mfp` and
  `WPA_AUTO_PERSONAL` is rejected with `-ENOTSUP`.

## Sample output

```console
<inf> main: stairs lighting starting
<inf> lights: LED strip ws2812@0: 12 steps x 51 LEDs
<inf> main: ready
<inf> presence: bottom: baseline 160 mm, trigger below 120 mm
<inf> presence: top: baseline 240 mm, trigger below 180 mm
<inf> presence: bottom: person detected at 87 mm (baseline 162 mm)
<inf> lights: lighting up from the bottom
<inf> presence: bottom: clear
<inf> lights: no motion for 10 s, turning off from the bottom
<inf> lights: stairs dark
```
