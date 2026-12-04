/*
 * Presence detection with two VL53L0X time-of-flight sensors.
 *
 * Each sensor looks across the stairs at its own end. First the empty
 * distance (baseline) is measured; a person is detected when the distance
 * drops clearly below it. The baseline slowly follows the environment while
 * nobody is there, and is re-learnt if something stays in front of a sensor
 * for too long (e.g. a box left on the stairs), so the light never gets
 * stuck on.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <stdlib.h>

#include <zephyr/device.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/pm/device.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include "stairs.h"

LOG_MODULE_REGISTER(presence, LOG_LEVEL_INF);

#define MAX_MM            CONFIG_STAIRS_SENSOR_MAX_MM
#define MIN_MARGIN_MM     30
#define CALIB_SAMPLES     15
#define RELEASE_SAMPLES   3
#define POLL_PERIOD_MS    5
#define FAULT_ERRORS      20
/* How often a faulty sensor is hardware-reset and re-initialised. */
#define FAULT_RETRY_MS    2000
/* Time the sensor is held powered down (XSHUT) during a reset. */
#define RESET_SETTLE_MS   10
#define STUCK_PRESENCE_MS (60 * 1000)

struct tof {
	enum stairs_side side;
	const struct device *dev;
	bool ready;
	bool faulty;
	bool calibrated;
	int calib[CALIB_SAMPLES];
	int calib_count;
	int baseline_mm;
	int threshold_mm;
	int last_mm;
	uint8_t close_count;
	uint8_t far_count;
	bool present;
	int64_t present_since;
	uint32_t errors;
	int64_t next_try;
	/* Updated every poll by this sensor's own thread, read by the watchdog. */
	atomic_t heartbeat;
};

static struct tof sensors[STAIRS_SIDE_COUNT] = {
	[STAIRS_BOTTOM] = {
		.side = STAIRS_BOTTOM,
		.dev = DEVICE_DT_GET(DT_ALIAS(sensor_bottom)),
	},
	[STAIRS_TOP] = {
		.side = STAIRS_TOP,
		.dev = DEVICE_DT_GET(DT_ALIAS(sensor_top)),
	},
};

K_MSGQ_DEFINE(presence_q, sizeof(struct presence_event), 16, 4);

static int read_mm(const struct device *dev, int *mm)
{
	struct sensor_value val;
	int rc;

	/* The first fetch also powers the sensor up (XSHUT) and initialises
	 * it; on failure the driver retries that on the next fetch.
	 */
	rc = sensor_sample_fetch(dev);
	if (rc) {
		return rc;
	}

	rc = sensor_channel_get(dev, SENSOR_CHAN_DISTANCE, &val);
	if (rc) {
		return rc;
	}

	int64_t d = sensor_value_to_milli(&val);

	/* Out of range is reported as ~8190 mm; treat it as "nothing there". */
	*mm = (d <= 0 || d >= MAX_MM) ? MAX_MM : (int)d;
	return 0;
}

static int cmp_int(const void *a, const void *b)
{
	return *(const int *)a - *(const int *)b;
}

static void set_baseline(struct tof *s, int baseline_mm)
{
	int margin = CLAMP(baseline_mm / 4, MIN_MARGIN_MM, CONFIG_STAIRS_TRIGGER_MARGIN_MM);

	s->baseline_mm = baseline_mm;
	s->threshold_mm = baseline_mm - margin;
}

/* Collects readings without blocking; the median becomes the baseline. */
static void calibrate(struct tof *s, int mm)
{
	s->calib[s->calib_count++] = mm;
	if (s->calib_count < CALIB_SAMPLES) {
		return;
	}

	qsort(s->calib, CALIB_SAMPLES, sizeof(s->calib[0]), cmp_int);
	set_baseline(s, s->calib[CALIB_SAMPLES / 2]);
	s->last_mm = s->baseline_mm;
	s->calibrated = true;
	LOG_INF("%s: baseline %d mm, trigger below %d mm",
		stairs_side_name(s->side), s->baseline_mm, s->threshold_mm);
}

static void emit(struct tof *s, bool entered)
{
	struct presence_event evt = {.side = s->side, .entered = entered};

	/* Dropping a refresh event when the queue is full is harmless. */
	(void)k_msgq_put(&presence_q, &evt, K_NO_WAIT);
}

static void process(struct tof *s, int mm, int64_t now)
{
	s->last_mm = mm;

	if (mm < s->threshold_mm) {
		s->far_count = 0;
		if (s->present) {
			if (now - s->present_since > STUCK_PRESENCE_MS) {
				LOG_WRN("%s: object stays at %d mm for %d s, re-learning baseline",
					stairs_side_name(s->side), mm, STUCK_PRESENCE_MS / 1000);
				set_baseline(s, mm);
				s->present = false;
				return;
			}
			emit(s, false);
		} else if (++s->close_count >= CONFIG_STAIRS_TRIGGER_SAMPLES) {
			s->present = true;
			s->present_since = now;
			LOG_INF("%s: person detected at %d mm (baseline %d mm)",
				stairs_side_name(s->side), mm, s->baseline_mm);
			emit(s, true);
		}
		return;
	}

	s->close_count = 0;
	if (s->present) {
		if (++s->far_count >= RELEASE_SAMPLES) {
			s->present = false;
			LOG_INF("%s: clear", stairs_side_name(s->side));
		}
		return;
	}

	/* Nobody there: let the baseline follow slow changes of the scene,
	 * at most 1 mm per reading so that single out-of-range spikes do not
	 * drag it away. Readings below the threshold never get here, so a
	 * person is never learnt as background.
	 */
	if (mm != s->baseline_mm) {
		set_baseline(s, s->baseline_mm + (mm > s->baseline_mm ? 1 : -1));
	}
}

/* Hardware-resets one sensor through its XSHUT line and makes the driver run
 * its full power-up and init sequence again. Returns 0 if the sensor
 * re-initialised, negative if it is still not answering.
 */
static int sensor_reset(const struct device *dev)
{
	int rc;

	/* Pull XSHUT low (power the sensor down), hold, then release it and
	 * let the driver re-initialise from scratch.
	 */
	(void)pm_device_action_run(dev, PM_DEVICE_ACTION_SUSPEND);
	k_msleep(RESET_SETTLE_MS);

	rc = pm_device_action_run(dev, PM_DEVICE_ACTION_RESUME);
	if (rc == -EALREADY) {
		rc = 0;
	}
	return rc;
}

static void poll_sensor(struct tof *s, int64_t now)
{
	int mm;
	int rc;

	if (s->faulty) {
		if (now < s->next_try) {
			return;
		}
		s->next_try = now + FAULT_RETRY_MS;

		if (sensor_reset(s->dev) != 0) {
			return; /* still down, reset again later */
		}

		LOG_INF("%s: sensor reset and re-initialised",
			stairs_side_name(s->side));
		s->faulty = false;
		s->errors = 0;
		/* Baseline is kept; an un-calibrated sensor calibrates below. */
	}

	rc = read_mm(s->dev, &mm);
	if (rc) {
		if (++s->errors >= FAULT_ERRORS) {
			s->faulty = true;
			s->present = false;
			s->next_try = now + FAULT_RETRY_MS;
			LOG_ERR("%s: sensor not responding (%d), resetting it every %d s",
				stairs_side_name(s->side), rc, FAULT_RETRY_MS / 1000);
		}
		return;
	}
	s->errors = 0;

	if (!s->calibrated) {
		calibrate(s, mm);
		return;
	}

	process(s, mm, now);
}

static const char *state_str(const struct tof *s)
{
	if (s->faulty) {
		return " FAULT";
	}
	return s->calibrated ? "" : " calibrating";
}

/* One thread per sensor, so the two buses are polled at the same time and a
 * sensor stuck in a reset cannot hold up the other one.
 */
static void presence_thread(void *p1, void *p2, void *p3)
{
	struct tof *s = p1;
	int64_t next_status = 0;

	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	while (true) {
		int64_t now = k_uptime_get();

		poll_sensor(s, now);

		if (CONFIG_STAIRS_STATUS_PERIOD_MS > 0 && now >= next_status) {
			LOG_INF("%s %4d/%4d mm%s", stairs_side_name(s->side),
				s->last_mm, s->threshold_mm, state_str(s));
			next_status = now + CONFIG_STAIRS_STATUS_PERIOD_MS;
		}

		atomic_set(&s->heartbeat, (atomic_val_t)k_uptime_get_32());
		k_msleep(POLL_PERIOD_MS);
	}
}

K_THREAD_STACK_ARRAY_DEFINE(presence_stacks, STAIRS_SIDE_COUNT, 2048);
static struct k_thread presence_tids[STAIRS_SIDE_COUNT];
static const char *const thread_names[STAIRS_SIDE_COUNT] = {
	[STAIRS_BOTTOM] = "presence_bottom",
	[STAIRS_TOP] = "presence_top",
};

int presence_start(void)
{
	int ready = 0;

	for (int i = 0; i < STAIRS_SIDE_COUNT; i++) {
		struct tof *s = &sensors[i];

		s->ready = device_is_ready(s->dev);
		if (s->ready) {
			ready++;
		} else {
			/* Absent or not answering at boot: the thread will reset
			 * it over XSHUT and pick it up as soon as it responds.
			 */
			s->faulty = true;
			s->next_try = 0;
			LOG_WRN("%s: sensor %s not ready at boot, will reset and retry",
				stairs_side_name(s->side), s->dev->name);
		}

		atomic_set(&s->heartbeat, (atomic_val_t)k_uptime_get_32());
	}

	/* Always run the threads: a sensor that is down now can be recovered. */
	for (int i = 0; i < STAIRS_SIDE_COUNT; i++) {
		k_thread_create(&presence_tids[i], presence_stacks[i],
				K_THREAD_STACK_SIZEOF(presence_stacks[i]),
				presence_thread, &sensors[i], NULL, NULL,
				K_PRIO_PREEMPT(5), 0, K_NO_WAIT);
		k_thread_name_set(&presence_tids[i], thread_names[i]);
	}

	return ready;
}

int presence_get_event(struct presence_event *evt, int32_t timeout_ms)
{
	return k_msgq_get(&presence_q, evt, K_MSEC(timeout_ms));
}

uint32_t presence_heartbeat(void)
{
	uint32_t now = k_uptime_get_32();
	uint32_t oldest = now;

	/* Return whichever sensor thread last ran longest ago, so a hang in
	 * either one is seen by the watchdog (unsigned math is wrap-safe).
	 */
	for (int i = 0; i < STAIRS_SIDE_COUNT; i++) {
		uint32_t hb = (uint32_t)atomic_get(&sensors[i].heartbeat);

		if ((now - hb) > (now - oldest)) {
			oldest = hb;
		}
	}

	return oldest;
}
