/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

/* Offline only. The Python reader supplies one native timestamp and one
 * Linux can_frame per record. UINT32_MAX requests a snapshot at that time. */
#include <linux/can/error.h>
#include <stdio.h>
#include <time.h>

#include "batteryd.h"
#include "jserdes.h"

static uint64_t replayMs = 0;

int __wrap_clock_gettime(clockid_t clock, struct timespec *value) {

    (void)clock;
    value->tv_sec = replayMs / 1000;
    value->tv_nsec = (replayMs % 1000) * 1000000;
    return 0;
}

static int report(MetricsStore *store) {

    Config config = {.nodeId = "offline", .interface = "replay"};
    BatterySnapshot snap = {0};
    json_t *result = NULL;
    int status = 0;

    metrics_store_get(store, &snap);
    result = json_serialize_battery(RESOURCE_SNAPSHOT, &snap, &config, NULL);
    if (!result) {
        return -1;
    }

    json_object_set_new(result, "accepted", json_integer(snap.accepted));
    json_object_set_new(result, "invalid", json_integer(snap.invalid));
    json_object_set_new(result, "unsupported", json_integer(snap.unsupported));
    json_object_set_new(result, "can_errors", json_integer(snap.canErrors));
    status = json_dumpf(result, stdout, JSON_COMPACT);
    json_decref(result);
    if (status || putchar('\n') == EOF || fflush(stdout)) {
        return -1;
    }
    return 0;
}

static int replay(MetricsStore *store) {

    struct can_frame frame = {0};
    uint64_t timeMs = 0;
    size_t size = 0;
    bool started = false;
    bool busOff = false;
    bool error = false;

    for (;;) {
        size = fread(&timeMs, 1, sizeof(timeMs), stdin);
        if (!size && feof(stdin)) {
            return started ? 0 : -1;
        }
        if (size != sizeof(timeMs) || timeMs < replayMs ||
            fread(&frame, 1, sizeof(frame), stdin) != sizeof(frame)) {
            return -1;
        }

        replayMs = timeMs;
        if (!started) {
            metrics_store_link(store, CAN_ONLINE, 0);
            started = true;
        }
        if (frame.can_id == UINT32_MAX) {
            if (report(store)) {
                return -1;
            }
            continue;
        }

        error = (frame.can_id & CAN_ERR_FLAG) != 0;
        if (busOff && (!error || ((frame.can_id & CAN_ERR_RESTARTED) &&
                                  !(frame.can_id & CAN_ERR_BUSOFF)))) {
            metrics_store_link(store, CAN_ONLINE, 0);
            busOff = false;
        }

        metrics_store_frame_at(store, &frame, replayMs);
        if (error && (frame.can_id & CAN_ERR_BUSOFF)) {
            busOff = true;
        }
    }
}

int main(void) {

    MetricsStore store = {0};
    int status = 0;

    if (metrics_store_init(&store, MAX_AGE_MS, NULL, NULL)) {
        return 1;
    }
    status = replay(&store);
    metrics_store_free(&store);
    return status ? 1 : 0;
}
