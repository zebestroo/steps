/*
 * Stairs LED animation.
 *
 * Step 0 is the bottom step. When a person is detected at one end, a wave
 * lights the steps one after another starting from that end (two people
 * entering from both ends start two waves). The stairs stay lit while any
 * sensor keeps seeing motion and for STAIRS_HOLD_MS after that; then the
 * light goes out in the direction of travel. Every step fades smoothly.
 * The animation never blocks, so motion is tracked during it.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/drivers/led_strip.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

#include "stairs.h"

LOG_MODULE_REGISTER(lights, LOG_LEVEL_INF);

#define STRIP_NODE DT_ALIAS(led_strip)
#define STEPS      CONFIG_STAIRS_STEPS
#define LEDS       CONFIG_STAIRS_LEDS_PER_STEP
#define NUM_PIXELS (STEPS * LEDS)
#define NO_WAVE    (-1)

BUILD_ASSERT(NUM_PIXELS <= DT_PROP(STRIP_NODE, chain_length),
	     "STAIRS_STEPS * STAIRS_LEDS_PER_STEP exceeds the strip chain-length");

enum phase {
	PHASE_IDLE,
	PHASE_ON,
	PHASE_OFF,
};

static const struct device *const strip = DEVICE_DT_GET(STRIP_NODE);
static struct led_rgb pixels[NUM_PIXELS];

static enum phase phase = PHASE_IDLE;
static bool target[STEPS];
static uint8_t level[STEPS];
static uint8_t shown[STEPS];

/* Start time of the "on" wave from each end, or NO_WAVE */
static int64_t on_start[STAIRS_SIDE_COUNT] = {NO_WAVE, NO_WAVE};
static enum stairs_side first_side;
static int64_t off_start;
static int64_t last_motion;
static int64_t last_tick;
/* The strip keeps its state, so data is only sent when something changes. */
static bool dirty = true;

/* Position of a step counted from the given end of the stairs. */
static int order_from(enum stairs_side side, int step)
{
	return side == STAIRS_BOTTOM ? step : STEPS - 1 - step;
}

static int wave_reach(int64_t start, int64_t now)
{
	return (int)((now - start) / CONFIG_STAIRS_STEP_DELAY_MS);
}

int lights_init(void)
{
	if (!device_is_ready(strip)) {
		LOG_ERR("LED strip %s not ready", strip->name);
		return -ENODEV;
	}

	LOG_INF("LED strip %s: %d steps x %d LEDs", strip->name, STEPS, LEDS);
	last_tick = k_uptime_get();
	return 0;
}

void lights_on_motion(const struct presence_event *evt, int64_t now)
{
	last_motion = now;

	if (!evt->entered) {
		return;
	}

	if (phase != PHASE_ON) {
		phase = PHASE_ON;
		on_start[STAIRS_BOTTOM] = NO_WAVE;
		on_start[STAIRS_TOP] = NO_WAVE;
		first_side = evt->side;
		LOG_INF("lighting up from the %s", stairs_side_name(evt->side));
	}

	if (on_start[evt->side] == NO_WAVE) {
		on_start[evt->side] = now;
	}
}

static bool all_steps(bool on)
{
	for (int i = 0; i < STEPS; i++) {
		if (target[i] != on || level[i] != (on ? UINT8_MAX : 0)) {
			return false;
		}
	}
	return true;
}

static void advance_phase(int64_t now)
{
	switch (phase) {
	case PHASE_IDLE:
		break;

	case PHASE_ON:
		for (int side = 0; side < STAIRS_SIDE_COUNT; side++) {
			if (on_start[side] == NO_WAVE) {
				continue;
			}
			int reach = wave_reach(on_start[side], now);

			for (int i = 0; i < STEPS; i++) {
				if (order_from(side, i) <= reach) {
					target[i] = true;
				}
			}
		}

		if (all_steps(true) && now - last_motion >= CONFIG_STAIRS_HOLD_MS) {
			phase = PHASE_OFF;
			off_start = now;
			LOG_INF("no motion for %d s, turning off from the %s",
				CONFIG_STAIRS_HOLD_MS / 1000, stairs_side_name(first_side));
		}
		break;

	case PHASE_OFF: {
		int reach = wave_reach(off_start, now);

		for (int i = 0; i < STEPS; i++) {
			if (order_from(first_side, i) <= reach) {
				target[i] = false;
			}
		}

		if (all_steps(false)) {
			phase = PHASE_IDLE;
			LOG_INF("stairs dark");
		}
		break;
	}
	}
}

static void fade(int64_t now)
{
	int64_t dt = now - last_tick;
	int delta;

	if (dt <= 0) {
		return;
	}
	last_tick = now;

	delta = (int)MIN(dt * UINT8_MAX / MAX(CONFIG_STAIRS_FADE_MS, 1), UINT8_MAX);
	delta = MAX(delta, 1);

	for (int i = 0; i < STEPS; i++) {
		int l = level[i];

		l = target[i] ? MIN(l + delta, UINT8_MAX) : MAX(l - delta, 0);
		level[i] = (uint8_t)l;
	}
}

static uint8_t scale(uint8_t color, uint8_t lvl)
{
	/* Quadratic curve so fades look even to the eye. */
	uint32_t perceived = (uint32_t)lvl * lvl / UINT8_MAX;

	return (uint8_t)((uint32_t)color * perceived * CONFIG_STAIRS_BRIGHTNESS /
			 (UINT8_MAX * UINT8_MAX));
}

static void push(void)
{
	int rc;

	if (!dirty && memcmp(shown, level, sizeof(level)) == 0) {
		return;
	}

	for (int i = 0; i < STEPS; i++) {
		struct led_rgb c = {
			.r = scale(CONFIG_STAIRS_COLOR_R, level[i]),
			.g = scale(CONFIG_STAIRS_COLOR_G, level[i]),
			.b = scale(CONFIG_STAIRS_COLOR_B, level[i]),
		};

		for (int j = 0; j < LEDS; j++) {
			pixels[i * LEDS + j] = c;
		}
	}

	rc = led_strip_update_rgb(strip, pixels, NUM_PIXELS);
	if (rc) {
		LOG_ERR("strip update failed: %d", rc);
		return;
	}

	memcpy(shown, level, sizeof(level));
	dirty = false;
}

void lights_update(int64_t now)
{
	advance_phase(now);
	fade(now);
	push();
}
