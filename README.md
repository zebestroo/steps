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
  answer is retried every 2 s and picked up as soon as it responds, without
  a reset. If a sensor that worked stops responding for 60 s, the board
  reboots, because the driver cannot re-initialise it at runtime. A hardware
  watchdog resets the board if the sensor thread hangs.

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

## Known issues

### Top sensor does not respond

The top VL53L0X sits at the end of a 2–3 m cable. On the bus it answers
its address (`i2c scan` shows `0x29` on `i2c0`), but every register access
fails: reading the model ID register `0xC0` returns an error, while the
bottom sensor on the same driver returns `0xEE` every time. The fault
remains with the LED power supply disconnected, so it is not interference
from the strip. The firmware runs with the bottom sensor only and logs:

```
<err> presence: top: sensor not responding (-19), retrying every 2 s
```

An address ACK that works while data transfers fail is the typical sign of
a weak I2C line. The likely causes are cable capacitance over 2–3 m with
only the ESP32 internal pull-ups (~45 kΩ), a bad SDA/SCL contact, or a
faulty sensor. The bus already runs at 100 kHz, the lowest rate the ESP32
I2C driver supports, so it cannot be slowed down in firmware.

Steps to fix:

1. **Find out whether it is the sensor or the cable.** Connect the top
   sensor to the board with short wires (10–20 cm) on the same pins, or
   swap the two sensors. If it works on short wires, the cable is the
   problem. Otherwise check the solder joints or replace the sensor.
2. **Strong pull-ups.** Add 2.2 kΩ resistors from SDA (GPIO8) and SCL
   (GPIO9) to 3.3 V, close to the board.
3. **Twisted pair cable** (Cat5e). Pair SDA with GND and SCL with GND, and
   keep SDA and SCL out of the same pair. Route the cable away from the LED
   power wires. Thinner wires do not help.
4. **Most robust: a differential I2C extender.** Put a PCA9615 module at
   each end of a Cat5e cable (e.g. SparkFun QwiicBus EndPoint or a generic
   PCA9615 board, ideally with RJ45). Use one twisted pair each for
   DSCL+/− and DSDA+/−, one pair for 3.3 V/GND, and the fourth pair for
   XSHUT (GPIO10) with GND. Enable the modules' on-board pull-ups on the
   single-ended side. The extender is transparent to the firmware.

No firmware change is needed after the fix. The top sensor is picked up
within 2 s and the log shows `top: baseline … mm`.

### Random colored pixels

Single LEDs sometimes flash in random colors. The firmware sends the same
color to every LED of a step, so this is a data or power problem on the
strip. The ESP32 drives the data line at 3.3 V, which is marginal for
WS2812 LEDs powered from 5 V, especially when the supply sags at full
brightness. Fixes:

* a 3.3 → 5 V level shifter (74HCT245 or 74AHCT125) on the data line;
* a 220–470 Ω series resistor on the data line near the ESP32;
* a solid common ground between the strip and the board, and a 1000 µF
  capacitor across the strip power input.

## Sample output

```console
<inf> main: stairs lighting starting
<inf> lights: LED strip ws2812@0: 12 steps x 51 LEDs
<inf> main: ready
<inf> presence: bottom: baseline 160 mm, trigger below 120 mm
<err> presence: top: sensor not responding (-19), retrying every 2 s
<inf> presence: bottom: person detected at 87 mm (baseline 162 mm)
<inf> lights: lighting up from the bottom
<inf> presence: bottom: clear
<inf> lights: no motion for 10 s, turning off from the bottom
<inf> lights: stairs dark
```
