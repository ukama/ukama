/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <linux/can/error.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "alarms.h"
#include "battery_limits.h"

static uint64_t monoMs = 10000;
static uint64_t wallMs = 1700000000000ULL;
static int raises = 0;
static int clears = 0;

int __wrap_clock_gettime(clockid_t clock, struct timespec *ts) {

    uint64_t ms = clock == CLOCK_REALTIME ? wallMs : monoMs;

    ts->tv_sec = ms / 1000;
    ts->tv_nsec = (ms % 1000) * 1000000;
    return 0;
}

static void check(bool ok, const char *message) {

    if (!ok) {
        fprintf(stderr, "FAIL  %s\n", message);
        exit(1);
    }
    printf("PASS  %s\n", message);
}

static bool active(uint32_t alarms, const char *name) {

    unsigned i = 0;

    for (i = 0; alarm_name(i); i++) {
        if (!strcmp(alarm_name(i), name)) {
            return (alarms & (1u << i)) != 0;
        }
    }
    return false;
}

static void changed(void *context, uint32_t mask, uint32_t alarms) {

    (void)context;
    if (active(mask, "high_temperature")) {
        if (active(alarms, "high_temperature")) {
            raises++;
        } else {
            clears++;
        }
    }
}

int main(void) {

    const struct can_frame cycle[] = {
        {.can_id = 0x351, .len = 8, .data = {0x14, 2, 200, 0, 250}},
        {.can_id = 0x355, .len = 4, .data = {75, 0, 98}},
        {.can_id = 0x356, .len = 6, .data = {0x9c, 0x13, 20, 0, 250}},
        {.can_id = 0x359, .len = 7, .data = {0, 0, 0, 0, 1, 'P', 'N'}},
        {.can_id = 0x35C, .len = 2, .data = {0xC0}},
        {.can_id = 0x35E, .len = 8, .data = "PYLON   "}
    };
    MetricsStore store = {0};
    BatterySnapshot snap = {0};
    struct can_frame frame = {0};
    uint64_t stamp = wallMs;
    size_t i = 0;

    check(metrics_store_init(&store, 3500, changed, NULL) == 0, "Start store");
    metrics_store_link(&store, CAN_ONLINE, 0);
    metrics_store_get(&store, &snap);
    check(!battery_receiving(&snap) && !battery_complete(&snap),
          "An open interface alone cannot establish communication");

    for (i = 0; i < GROUP_COUNT; i++) {
        metrics_store_frame(&store, &cycle[i]);
    }
    metrics_store_get(&store, &snap);
    check(battery_complete(&snap) && snap.accepted == 6 && !snap.alarms &&
          !strcmp(limits_reason(&snap, true), "monitor_only"),
          "Complete monitoring snapshot cannot grant authority");

    monoMs += 3499;
    wallMs -= 60000;
    metrics_store_frame(&store, &cycle[GROUP_SOC]);
    metrics_store_get(&store, &snap);
    check(battery_complete(&snap),
          "Wall clock correction leaves monotonic age unchanged");
    monoMs++;
    metrics_store_get(&store, &snap);
    check(snap.samples[GROUP_LIMITS].quality == QUALITY_STALE &&
          snap.samples[GROUP_LIMITS].observedMs == stamp &&
          snap.samples[GROUP_SOC].quality == QUALITY_VALID &&
          active(snap.alarms, "limits_unavailable") &&
          active(snap.alarms, "permissions_unavailable"),
          "Expiry at the exact deadline while SOC keeps updating");

    metrics_store_link(&store, CAN_OFFLINE, 19);
    metrics_store_link(&store, CAN_ONLINE, 0);
    frame = cycle[GROUP_LIMITS];
    frame.len = 2;
    metrics_store_frame(&store, &frame);
    metrics_store_get(&store, &snap);
    check(snap.session == 2 && snap.samples[GROUP_LIMITS].observedMs == 0 &&
          snap.samples[GROUP_LIMITS].quality == QUALITY_INVALID &&
          active(snap.alarms, "limits_unavailable"),
          "Reconnect and bad first data cannot inherit timestamps "
          "or clear missing limits");
    metrics_store_frame(&store, &cycle[GROUP_LIMITS]);
    metrics_store_get(&store, &snap);
    check(!active(snap.alarms, "limits_unavailable") &&
          active(snap.alarms, "permissions_unavailable"),
          "Each missing group requires its own recovery");

    frame = cycle[GROUP_LIMITS];
    frame.data[2] = 0;
    metrics_store_frame(&store, &frame);
    metrics_store_get(&store, &snap);
    check(snap.samples[GROUP_LIMITS].quality == QUALITY_VALID &&
          !strcmp(limits_reason(&snap, true), "zero_charge_limit"),
          "Zero current is a valid inhibit");
    stamp = wallMs;
    monoMs += 10;
    wallMs += 10;
    frame.len = 3;
    metrics_store_frame(&store, &frame);
    metrics_store_get(&store, &snap);
    check(snap.samples[GROUP_LIMITS].quality == QUALITY_INVALID &&
          snap.samples[GROUP_LIMITS].observedMs == stamp &&
          !strcmp(limits_reason(&snap, true), "limits_unavailable"),
          "Short replacement invalidates the previous limit immediately");

    frame = cycle[GROUP_ALARMS];
    frame.data[0] = 8;
    metrics_store_frame(&store, &frame);
    metrics_store_frame(&store, &frame);
    metrics_store_get(&store, &snap);
    check(raises == 1 && clears == 0 && active(snap.alarms, "high_temperature"),
          "A repeated protection causes one notification");
    monoMs += 5000;
    wallMs += 5000;
    metrics_store_tick(&store);
    metrics_store_get(&store, &snap);
    check(!clears && active(snap.alarms, "high_temperature") &&
          active(snap.alarms, "communication_lost"),
          "BMS silence cannot clear a protection");
    metrics_store_frame_at(&store, &cycle[GROUP_ALARMS], wallMs - 3600);
    metrics_store_get(&store, &snap);
    check(snap.delayed == 1 && !clears,
          "Drop expired frames from the socket backlog");
    metrics_store_frame_at(&store, &cycle[GROUP_ALARMS], wallMs - 3000);
    metrics_store_get(&store, &snap);
    check(clears == 1 &&
          snap.samples[GROUP_ALARMS].monotonicMs == monoMs - 3000,
          "Fresh recovery preserves the original receive age and clears once");

    frame = (struct can_frame){
        .can_id = CAN_ERR_FLAG | CAN_ERR_BUSOFF,
        .len = 8
    };
    metrics_store_frame(&store, &frame);
    metrics_store_get(&store, &snap);
    check(snap.busOffs == 1 && !battery_receiving(&snap) &&
          active(snap.alarms, "can_bus_off"),
          "Bus-off invalidates all samples immediately");
    metrics_store_link(&store, CAN_ONLINE, 0);
    metrics_store_frame(&store, &cycle[GROUP_PACK]);
    metrics_store_get(&store, &snap);
    check(snap.session == 3 && !battery_complete(&snap) &&
          snap.samples[GROUP_SOC].quality == QUALITY_UNKNOWN,
          "No old SOC after bus-off recovery");

    frame = (struct can_frame){.can_id = 0x35A, .len = 8};
    metrics_store_frame(&store, &frame);
    metrics_store_frame(&store, &cycle[GROUP_PACK]);
    metrics_store_get(&store, &snap);
    check(snap.profileMismatch && !battery_receiving(&snap) &&
          snap.samples[GROUP_PACK].quality == QUALITY_UNSUPPORTED &&
          active(snap.alarms, "unsupported_profile"),
          "A shared identifier cannot override an unsupported profile");

    metrics_store_free(&store);
    return 0;
}
