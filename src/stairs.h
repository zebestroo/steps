/*
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef STAIRS_H_
#define STAIRS_H_

#include <stdbool.h>
#include <stdint.h>

enum stairs_side {
	STAIRS_BOTTOM,
	STAIRS_TOP,
	STAIRS_SIDE_COUNT,
};

const char *stairs_side_name(enum stairs_side side);

/* Presence detection (presence.c) */

struct presence_event {
	enum stairs_side side;
	/* true on the first detection, false while the person is still there */
	bool entered;
};

/* Starts the polling thread (sensors are calibrated there).
 * Returns the number of sensors whose driver initialised.
 */
int presence_start(void);

/* Waits up to timeout_ms for the next event. Returns 0 or -EAGAIN. */
int presence_get_event(struct presence_event *evt, int32_t timeout_ms);

/* 32-bit uptime (ms) of the last completed polling cycle, for the watchdog.
 * Compare with unsigned subtraction, it wraps after ~49 days.
 */
uint32_t presence_heartbeat(void);

/* LED animation (lights.c) */

int lights_init(void);

void lights_on_motion(const struct presence_event *evt, int64_t now);

/* Advances the animation and pushes it to the strip. */
void lights_update(int64_t now);

#endif /* STAIRS_H_ */
