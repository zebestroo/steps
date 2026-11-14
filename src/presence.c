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
#include <zephyr/logging/log_ctrl.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/sys/util.h>

#include "stairs.h"

LOG_MODULE_REGISTER(presence, LOG_LEVEL_INF);

#define MAX_MM            CONFIG_STAIRS_SENSOR_MAX_MM
#define MIN_MARGIN_MM     30
#define CALIB_SAMPLES     15
#define RELEASE_SAMPLES   3
#define POLL_PERIOD_MS    20
#define FAULT_ERRORS      20
#define FAULT_RETRY_MS    2000
/* A sensor that worked and then stopped responding for this long can only
 * be brought back by a reset: the driver cannot re-initialise it at runtime.
 */
#define FAULT_REBOOT_MS   (60 * 1000)
#define STUCK_PRESENCE_MS (60 * 1000)

struct tof {
	enum stairs_side side;
	const struct device *dev;
	bool ready;
	bool faulty;
	bool was_working;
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
	int64_t fault_since;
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

static atomic_t heartbeat_ms;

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

static void poll_sensor(struct tof *s, int64_t now)
{
	int mm;
	int rc;

	if (!s->ready || (s->faulty && now < s->next_try)) {
		return;
	}

	rc = read_mm(s->dev, &mm);
	if (rc) {
		s->errors++;
		if (!s->faulty && s->errors >= FAULT_ERRORS) {
			s->faulty = true;
			s->present = false;
			s->fault_since = now;
			LOG_ERR("%s: sensor not responding (%d), retrying every %d s",
				stairs_side_name(s->side), rc, FAULT_RETRY_MS / 1000);
		}

		if (s->faulty) {
			s->next_try = now + FAULT_RETRY_MS;
			if (s->was_working && now - s->fault_since >= FAULT_REBOOT_MS) {
				LOG_ERR("%s: sensor lost for %d s, rebooting",
					stairs_side_name(s->side), FAULT_REBOOT_MS / 1000);
				LOG_PANIC();
				sys_reboot(SYS_REBOOT_COLD);
			}
		}
		return;
	}

	if (s->faulty) {
		LOG_INF("%s: sensor responding again", stairs_side_name(s->side));
		s->faulty = false;
	}
	s->errors = 0;
	s->was_working = true;

	if (!s->calibrated) {
		calibrate(s, mm);
		return;
	}

	process(s, mm, now);
}

static const char *state_str(const struct tof *s)
{
	if (!s->ready || s->faulty) {
		return " FAULT";
	}
	return s->calibrated ? "" : " calibrating";
}

static void presence_thread(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	int64_t next_status = 0;

	while (true) {
		int64_t now = k_uptime_get();

		for (int i = 0; i < STAIRS_SIDE_COUNT; i++) {
			poll_sensor(&sensors[i], now);
		}

		if (CONFIG_STAIRS_STATUS_PERIOD_MS > 0 && now >= next_status) {
			const struct tof *b = &sensors[STAIRS_BOTTOM];
			const struct tof *t = &sensors[STAIRS_TOP];

			LOG_INF("bottom %4d/%4d mm%s | top %4d/%4d mm%s",
				b->last_mm, b->threshold_mm, state_str(b),
				t->last_mm, t->threshold_mm, state_str(t));
			next_status = now + CONFIG_STAIRS_STATUS_PERIOD_MS;
		}

		atomic_set(&heartbeat_ms, (atomic_val_t)k_uptime_get_32());
		k_msleep(POLL_PERIOD_MS);
	}
}

K_THREAD_STACK_DEFINE(presence_stack, 2048);
static struct k_thread presence_tid;

int presence_start(void)
{
	int ready = 0;

	for (int i = 0; i < STAIRS_SIDE_COUNT; i++) {
		struct tof *s = &sensors[i];

		s->ready = device_is_ready(s->dev);
		if (s->ready) {
			ready++;
		} else {
			LOG_ERR("%s: sensor driver %s failed to initialise",
				stairs_side_name(s->side), s->dev->name);
		}
	}

	atomic_set(&heartbeat_ms, (atomic_val_t)k_uptime_get_32());

	if (ready > 0) {
		k_thread_create(&presence_tid, presence_stack,
				K_THREAD_STACK_SIZEOF(presence_stack), presence_thread,
				NULL, NULL, NULL, K_PRIO_PREEMPT(5), 0, K_NO_WAIT);
		k_thread_name_set(&presence_tid, "presence");
	}

	return ready;
}

int presence_get_event(struct presence_event *evt, int32_t timeout_ms)
{
	return k_msgq_get(&presence_q, evt, K_MSEC(timeout_ms));
}

uint32_t presence_heartbeat(void)
{
	return (uint32_t)atomic_get(&heartbeat_ms);
}
