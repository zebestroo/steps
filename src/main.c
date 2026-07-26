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
#define BTM_DELTA 20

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

	middle_top = middle_sum_top / top_attempts;

	printk("Calculating middle (TOP) value...\nMiddle (TOP) value: %d (mm)\n", middle_top);


	int local_dist_btm = 0;
	int local_dist_top = 0;

	while (1) {
		ret = sensor_sample_fetch(dev_btm);
		if (ret) {
			printk("sensor_sample_fetch (btm) failed ret %d\n", ret);
		} else {

			//ret = sensor_channel_get(dev_btm, SENSOR_CHAN_PROX, &value);
			//printk("prox is %d\n", value.val1);

			ret = sensor_channel_get(dev_btm, SENSOR_CHAN_DISTANCE, &local_distance_value_btm);
			local_dist_btm = sensor_value_to_milli(&local_distance_value_btm);
			printk("distance (btm) is %d mm\n", local_dist_btm);

			if (local_dist_btm > 0 && local_dist_btm < middle_btm - BTM_DELTA) {
				printk("BTM: ACTION Detected!\n");
				printk("BTM: AVERS ACTIVATED!\n");
				make_avers(1);
				k_sleep(K_MSEC(5000));
				make_avers(0);
				local_dist_btm = 0;
			}
		}

		ret = sensor_sample_fetch(dev_btm);

		k_sleep(K_MSEC(50));
		ret = sensor_sample_fetch(dev_top);
		if (ret) {
			printk("sensor_sample_fetch (top) failed ret %d\n", ret);
		} else {

			//ret = sensor_channel_get(dev_btm, SENSOR_CHAN_PROX, &value);
			//printk("prox is %d\n", value.val1);

			ret = sensor_channel_get(dev_top, SENSOR_CHAN_DISTANCE, &local_distance_value_top);
			local_dist_top = sensor_value_to_milli(&local_distance_value_top);
			printk("distance (top) is %d mm\n", local_dist_top);

			if (local_dist_top > 0 && local_dist_top < middle_top - TOP_DELTA) {
				printk("TOP: ACTION Detected!\n");
				printk("TOP: REVERSE ACTIVATED!\n");
				make_revers(1);
				k_sleep(K_MSEC(5000));
				make_revers(0);
				local_dist_top = 0;
			}
		}

		ret = sensor_sample_fetch(dev_top);

		k_sleep(K_MSEC(50));
	}

	return 0;

}
