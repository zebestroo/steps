/*
 * Copyright (c) 2017 STMicroelectronics
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <string.h>

#define LOG_LEVEL 4
#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(main);

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/pm/device.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/sys/printk.h>
#include <zephyr/drivers/sensor/vl53l0x.h>
#include <zephyr/drivers/led_strip.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/sys/util.h>
#include <zephyr/sys/reboot.h>

#define STEPS_NUM 12
#define DIODES_PER_STEP_NUM 51
#define DELTA_TIME_PERIOD_FOR_UPDATE_ONE_STEP 500

#define STRIP_NODE		DT_ALIAS(led_strip)

#define STRIP_NUM_PIXELS	STEPS_NUM * DIODES_PER_STEP_NUM
/*
#else
#error Unable to determine length of LED strip
#endif
*/

#define DELAY_TIME K_MSEC(1000)

#define TOP_DELTA 100
#define BTM_DELTA 100	/* was 20 mm — below VL53L0X noise floor, caused false triggers */

/* Trigger confirmation: require this many consecutive below-threshold reads
 * before firing, so a single noisy/glitched sample can't light the strip. */
#define CONFIRM_SAMPLES 3
#define CONFIRM_INTERVAL_MS 30

/* After an animation the WS2812 current step corrupts the next few ToF reads.
 * Wait for the rail to settle, then flush the poisoned samples. */
#define COOLDOWN_MS 1000
#define FLUSH_SAMPLES 3
#define FLUSH_INTERVAL_MS 60

/* Re-arm: after firing, do not allow a new trigger until the sensor has
 * returned near baseline. Uses half the delta as a hysteresis release band. */
#define REARM_INTERVAL_MS 50
#define POLL_INTERVAL_MS 50

static uint8_t counter = 10;
static int middle_sum_top = 0;
static int middle_sum_btm = 0;
static int middle_top = 0;
static int middle_btm = 0;


static struct led_rgb pixels[STRIP_NUM_PIXELS];

static const struct device *const strip = DEVICE_DT_GET(STRIP_NODE);

void make_avers(bool on_or_off) {
	int rc;

	for (uint8_t step = 0; step < STEPS_NUM; step++) {
		memset(&pixels[step * DIODES_PER_STEP_NUM], on_or_off ? 0xFF : 0x00, sizeof(pixels) / STEPS_NUM);


		rc = led_strip_update_rgb(strip, pixels, STRIP_NUM_PIXELS);

		if (rc) {
			LOG_ERR("couldn't update strip: %d", rc);
		}

		k_sleep(K_MSEC(DELTA_TIME_PERIOD_FOR_UPDATE_ONE_STEP));
	}
}

void make_revers(bool on_or_off) {
	int rc;

	for (uint8_t step = 0; step < STEPS_NUM; step++) {
		memset(&pixels[(STEPS_NUM - step - 1) * DIODES_PER_STEP_NUM], on_or_off ? 0xFF : 0x00, sizeof(pixels) / STEPS_NUM);


		rc = led_strip_update_rgb(strip, pixels, STRIP_NUM_PIXELS);

		if (rc) {
			LOG_ERR("couldn't update strip: %d", rc);
		}

		k_sleep(K_MSEC(DELTA_TIME_PERIOD_FOR_UPDATE_ONE_STEP));
	}
}


/* Take a fresh single-shot measurement and return distance in mm,
 * or -1 on any I2C/driver error. */
static int read_distance(const struct device *dev)
{
	struct sensor_value value;
	int rc;

	rc = sensor_sample_fetch(dev);
	if (rc) {
		printk("sensor_sample_fetch failed ret %d\n", rc);
		return -1;
	}

	rc = sensor_channel_get(dev, SENSOR_CHAN_DISTANCE, &value);
	if (rc) {
		printk("sensor_channel_get failed ret %d\n", rc);
		return -1;
	}

	return sensor_value_to_milli(&value);
}

/* True only if CONFIRM_SAMPLES consecutive fresh reads are all below
 * (baseline - delta). Rejects single-sample noise/electrical glitches. */
static bool confirmed_trigger(const struct device *dev, int baseline, int delta)
{
	for (int i = 0; i < CONFIRM_SAMPLES; i++) {
		int d = read_distance(dev);

		if (!(d > 0 && d < baseline - delta)) {
			return false;
		}
		k_sleep(K_MSEC(CONFIRM_INTERVAL_MS));
	}
	return true;
}

/* Post-animation recovery: let the LED-strip current transient settle,
 * discard the corrupted samples taken across the switch-off, then block
 * until the sensor reports back near baseline (hysteresis release). This
 * is what prevents the strip firing a second time with nobody around. */
static void settle_and_rearm(const struct device *dev, int baseline, int delta)
{
	k_sleep(K_MSEC(COOLDOWN_MS));

	for (int i = 0; i < FLUSH_SAMPLES; i++) {
		(void)sensor_sample_fetch(dev);
		k_sleep(K_MSEC(FLUSH_INTERVAL_MS));
	}

	int d;
	do {
		d = read_distance(dev);
		k_sleep(K_MSEC(REARM_INTERVAL_MS));
	} while (d > 0 && d < baseline - delta / 2);
}

int main(void)
{

	k_sleep(K_MSEC(5000));

	const struct device *const uart_console_dev = DEVICE_DT_GET(DT_CHOSEN(zephyr_console));

	if (device_is_ready(uart_console_dev)) {
		pm_device_busy_set(uart_console_dev);
	}


	//const struct device *const dev = DEVICE_DT_GET_ONE(st_vl53l0x);
	const struct device *const dev_btm = DEVICE_DT_GET(DT_NODELABEL(st_vl53l0x_btm));
	const struct device *const dev_top = DEVICE_DT_GET(DT_NODELABEL(st_vl53l0x_top));
	//struct sensor_value value;
	struct sensor_value local_distance_value_btm;
	struct sensor_value local_distance_value_top;
	int ret;

	if (!device_is_ready(dev_btm)) {
		printk("sensor(dev_btm): device not ready.\n");
		k_sleep(K_MSEC(500));
		sys_reboot(SYS_REBOOT_COLD);
	}

	if (!device_is_ready(dev_top)) {
		printk("sensor(dev_top): device not ready.\n");
		k_sleep(K_MSEC(500));
		sys_reboot(SYS_REBOOT_COLD);
	}



	if (device_is_ready(strip)) {
		LOG_INF("Found LED strip device %s", strip->name);
	} else {
		LOG_ERR("LED strip device %s is not ready", strip->name);
		return 0;
	}

	LOG_INF("Displaying pattern on strip");





	printk("Let's Calculate Middle Value...\n");

	uint8_t btm_attempts = 0;
	uint8_t top_attempts = 0;

	for (uint8_t i = 0; i < counter; i++) {

		ret = sensor_sample_fetch(dev_btm);

		if (ret) {
			printk("sensor_sample_fetch (btm) failed ret %dLet's try again!\n", ret);
		} else {
			ret = sensor_channel_get(dev_btm, SENSOR_CHAN_DISTANCE, &local_distance_value_btm);
			if (ret) {
				printk("sensor_channel_get (btm) failed ret %d\n", ret);
			} else {
				int local_len = sensor_value_to_milli(&local_distance_value_btm);
				if (local_len > 0 && local_len < 2000) {
					middle_sum_btm += local_len;
					printk("Value %d was added to local (btm) sum!\n", local_len);
					btm_attempts += 1;
				}
			}
		}
		k_sleep(K_MSEC(200));
		
	};

	if (btm_attempts == 0) {
		printk("No valid BTM samples during calibration, rebooting...\n");
		k_sleep(K_MSEC(500));
		sys_reboot(SYS_REBOOT_COLD);
	}

	middle_btm = middle_sum_btm / btm_attempts;

	printk("Calculating middle (BTM) value...\nMiddle (BTM) value: %d (mm)\n", middle_btm);

	for (uint8_t i = 0; i < counter; i++) {

		ret = sensor_sample_fetch(dev_top);

		if (ret) {
			printk("sensor_sample_fetch (top) failed ret %dLet's try again!\n", ret);
		} else {
			ret = sensor_channel_get(dev_top, SENSOR_CHAN_DISTANCE, &local_distance_value_top);
			if (ret) {
				printk("sensor_channel_get (top) failed ret %d\n", ret);
			} else {
				int local_len = sensor_value_to_milli(&local_distance_value_top);
				if (local_len > 0 && local_len < 2000) {
					middle_sum_top += local_len;
					printk("Value %d was added to local (top) sum!\n", local_len);
					top_attempts += 1;
				}
			}
		}
		k_sleep(K_MSEC(200));
		
	};

	if (top_attempts == 0) {
		printk("No valid TOP samples during calibration, rebooting...\n");
		k_sleep(K_MSEC(500));
		sys_reboot(SYS_REBOOT_COLD);
	}

	middle_top = middle_sum_top / top_attempts;

	printk("Calculating middle (TOP) value...\nMiddle (TOP) value: %d (mm)\n", middle_top);


	int local_dist_btm = 0;
	int local_dist_top = 0;

	while (1) {
		local_dist_btm = read_distance(dev_btm);
		if (local_dist_btm >= 0) {
			printk("distance (btm) is %d mm\n", local_dist_btm);
		}

		if (local_dist_btm > 0 && local_dist_btm < middle_btm - BTM_DELTA &&
		    confirmed_trigger(dev_btm, middle_btm, BTM_DELTA)) {
			printk("BTM: ACTION Detected!\n");
			printk("BTM: AVERS ACTIVATED!\n");
			make_avers(1);
			k_sleep(K_MSEC(5000));
			make_avers(0);
			settle_and_rearm(dev_btm, middle_btm, BTM_DELTA);
			continue;	/* restart with fresh reads instead of falling into TOP */
		}

		k_sleep(K_MSEC(POLL_INTERVAL_MS));

		local_dist_top = read_distance(dev_top);
		if (local_dist_top >= 0) {
			printk("distance (top) is %d mm\n", local_dist_top);
		}

		if (local_dist_top > 0 && local_dist_top < middle_top - TOP_DELTA &&
		    confirmed_trigger(dev_top, middle_top, TOP_DELTA)) {
			printk("TOP: ACTION Detected!\n");
			printk("TOP: REVERSE ACTIVATED!\n");
			make_revers(1);
			k_sleep(K_MSEC(5000));
			make_revers(0);
			settle_and_rearm(dev_top, middle_top, TOP_DELTA);
			continue;	/* restart with fresh reads instead of falling into BTM */
		}

		k_sleep(K_MSEC(POLL_INTERVAL_MS));
	}

	return 0;

}
