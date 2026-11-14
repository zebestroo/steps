Automatic stairs lighting
#########################

Zephyr firmware for an ESP32-S3 that lights a staircase when someone walks
on it.

Hardware
********

============== ========= ===================================================
Part           Bus       Pins
============== ========= ===================================================
Top VL53L0X    i2c0      SDA GPIO8, SCL GPIO9, XSHUT GPIO10
Bottom VL53L0X i2c1      SDA GPIO11, SCL GPIO12, XSHUT GPIO13
WS2812 strip   i2s0      DATA GPIO48, 12 steps x 51 LEDs (612)
Logs           USB       USB Serial/JTAG, ``/dev/ttyACM0``
============== ========= ===================================================

The wiring lives in ``app.overlay``.

How it works
************

* On boot each sensor measures the empty distance across the stairs
  (median of 15 readings). That value is the baseline.
* A person is detected when the distance drops below the baseline by a
  margin (``STAIRS_TRIGGER_MARGIN_MM``, smaller for short baselines) for
  ``STAIRS_TRIGGER_SAMPLES`` readings in a row.
* The baseline follows slow changes in the scene. If something stays in
  front of a sensor for 60 s, it becomes the new baseline so the light
  does not stay on forever.
* When someone is detected, the steps light up one by one starting at that
  end. If people enter from both ends, two waves start. The light stays on
  while motion continues, plus ``STAIRS_HOLD_MS``. Then it goes out in the
  direction of travel. Each step fades in and out.
* If one sensor fails, the other keeps working. If a sensor stops
  responding, it is retried every second. A hardware watchdog resets the
  board if the sensor thread hangs.

Settings (step count, timings, color, brightness, thresholds) are Kconfig
options in ``Kconfig``. Override them in ``prj.conf``.

.. note::
   One WS2812 can draw ~60 mA at full white. ``prj.conf`` sets full
   brightness (``STAIRS_BRIGHTNESS=255``), so the whole strip in warm white
   draws up to ~24 A at 5 V. Size the power supply and wiring for that, or
   lower the brightness.

Building and flashing
*********************

The Zephyr toolchain runs in Docker. The sources stay in this folder and
are mounted into the container.

.. code-block:: console

   make image      # once: Zephyr v4.2.0 + ESP32-S3 toolchain
   make build
   make flash      # PORT=/dev/ttyACM0 by default
   make monitor    # logs, Ctrl+] to exit

Sample output
*************

.. code-block:: console

   <inf> main: stairs lighting starting
   <inf> lights: LED strip ws2812@0: 12 steps x 51 LEDs
   <inf> presence: bottom: baseline 812 mm, trigger below 662 mm
   <inf> presence: top: baseline 790 mm, trigger below 640 mm
   <inf> main: ready
   <inf> presence: bottom: person detected at 431 mm (baseline 812 mm)
   <inf> lights: lighting up from the bottom
   <inf> presence: bottom: clear
   <inf> lights: no motion for 10 s, turning off from the bottom
   <inf> lights: stairs dark
