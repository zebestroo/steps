/*
 * Automatic stairs lighting.
 *
 * Two VL53L0X distance sensors at the bottom and the top of the stairs detect
 * people; a WS2812 strip lights the steps in the direction of travel.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/device.h>
#include <zephyr/drivers/watchdog.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/reboot.h>

#include "stairs.h"

LOG_MODULE_REGISTER(main, LOG_LEVEL_INF);

#define TICK_MS            20
#define WDT_TIMEOUT_MS     5000
/* The presence thread must complete a cycle within this time. */
#define HEARTBEAT_LIMIT_MS 3000
#define NO_SENSOR_RETRY_MS 10000

static const struct device *const wdt = DEVICE_DT_GET(DT_ALIAS(watchdog0));
static int wdt_channel = -1;

const char *stairs_side_name(enum stairs_side side)
{
	return side == STAIRS_BOTTOM ? "bottom" : "top";
}

static void watchdog_start(void)
{
	struct wdt_timeout_cfg cfg = {
		.window.max = WDT_TIMEOUT_MS,
		.flags = WDT_FLAG_RESET_SOC,
	};
	int rc;

	if (!device_is_ready(wdt)) {
		LOG_WRN("watchdog not available");
		return;
	}

	wdt_channel = wdt_install_timeout(wdt, &cfg);
	if (wdt_channel < 0) {
		LOG_WRN("watchdog timeout install failed: %d", wdt_channel);
		return;
	}

	rc = wdt_setup(wdt, WDT_OPT_PAUSE_HALTED_BY_DBG);
	if (rc) {
		LOG_WRN("watchdog setup failed: %d", rc);
		wdt_channel = -1;
	}
}

static void watchdog_feed(void)
{
	if (wdt_channel < 0) {
		return;
	}

	/* Stop feeding if the presence thread hangs, so the board resets. */
	if ((uint32_t)(k_uptime_get_32() - presence_heartbeat()) > HEARTBEAT_LIMIT_MS) {
		return;
	}

	wdt_feed(wdt, wdt_channel);
}

int main(void)
{
	struct presence_event evt;
	int sensors;

	LOG_INF("stairs lighting starting");

	if (lights_init()) {
		/* Nothing useful can be done without the strip; a reset may help. */
		k_msleep(NO_SENSOR_RETRY_MS);
		sys_reboot(SYS_REBOOT_COLD);
	}

	/* Show the dark strip right away (clears garbage from power-up). */
	lights_update(k_uptime_get());

	sensors = presence_start();
	if (sensors == 0) {
		LOG_ERR("no sensor drivers, rebooting in %d s", NO_SENSOR_RETRY_MS / 1000);
		k_msleep(NO_SENSOR_RETRY_MS);
		sys_reboot(SYS_REBOOT_COLD);
	} else if (sensors < STAIRS_SIDE_COUNT) {
		LOG_WRN("running with one sensor only");
	}

	watchdog_start();
	LOG_INF("ready");

	while (true) {
		if (presence_get_event(&evt, TICK_MS) == 0) {
			do {
				lights_on_motion(&evt, k_uptime_get());
			} while (presence_get_event(&evt, 0) == 0);
		}

		lights_update(k_uptime_get());
		watchdog_feed();
	}

	return 0;
}
