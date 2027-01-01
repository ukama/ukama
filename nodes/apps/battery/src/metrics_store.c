/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <linux/can/error.h>
#include <string.h>
#include <time.h>

#include "alarms.h"
#include "metrics_store.h"

static uint64_t clock_ms(clockid_t clock) {

    struct timespec value = {0};

    clock_gettime(clock, &value);
    return (uint64_t)value.tv_sec * 1000 + value.tv_nsec / 1000000;
}

/* The per-group timestamp is the last successful decode. Expiry never
 * changes it, and a malformed packet never refreshes it. */
static void refresh(MetricsStore *store) {

    BatterySnapshot *snap = &store->snapshot;
    BatterySample *sample = NULL;
    uint32_t active = 0;
    uint32_t changed = 0;
    int i = 0;

    snap->nowMs = clock_ms(CLOCK_BOOTTIME);
    for (i = 0; i < GROUP_COUNT; i++) {
        sample = &snap->samples[i];
        if (sample->quality == QUALITY_VALID &&
            snap->nowMs - sample->monotonicMs >= snap->maxAgeMs) {
            sample->quality = QUALITY_STALE;
            snap->seq++;
        }
    }

    if (snap->state == CAN_STOPPED) {
        return;
    }
    active = alarms_active(snap);
    changed = active ^ snap->alarms;
    if (changed) {
        snap->alarms = active;
        snap->seq++;
        if (store->sink) {
            store->sink(store->context, changed, active);
        }
    }
}

static void invalidate(BatterySnapshot *snap, Quality quality) {

    int i = 0;

    for (i = 0; i < GROUP_COUNT; i++) {
        if (quality == QUALITY_UNSUPPORTED ||
            snap->samples[i].quality == QUALITY_VALID) {
            snap->samples[i].quality = quality;
        }
    }
}

int metrics_store_init(MetricsStore *store, uint32_t maxAgeMs,
                       AlarmSink sink, void *context) {

    if (!store || !maxAgeMs) {
        return -1;
    }

    memset(store, 0, sizeof(*store));
    store->snapshot.maxAgeMs = maxAgeMs;
    store->snapshot.state = CAN_STOPPED;
    store->sink = sink;
    store->context = context;
    return pthread_mutex_init(&store->lock, NULL);
}

void metrics_store_free(MetricsStore *store) {

    pthread_mutex_destroy(&store->lock);
}

void metrics_store_link(MetricsStore *store, CanState state, int errorNumber) {

    BatterySnapshot *snap = &store->snapshot;
    int i = 0;

    pthread_mutex_lock(&store->lock);
    if (snap->state != state || snap->linkError != errorNumber) {
        if (state == CAN_ONLINE && snap->state != CAN_ONLINE) {
            snap->session++;
            snap->openedMs = clock_ms(CLOCK_BOOTTIME);
            snap->profileMismatch = false;
            /* Keep the alarm bits until fresh readings arrive. */
            for (i = 0; i < GROUP_COUNT; i++) {
                snap->samples[i].quality = QUALITY_UNKNOWN;
                snap->samples[i].observedMs = 0;
                snap->samples[i].monotonicMs = 0;
            }
        } else if (state != CAN_ONLINE) {
            invalidate(snap, QUALITY_STALE);
        }
        snap->state = state;
        snap->linkError = errorNumber;
        snap->seq++;
    }
    refresh(store);
    pthread_mutex_unlock(&store->lock);
}

static void can_error(BatterySnapshot *snap, const struct can_frame *frame) {

    uint32_t code = frame->can_id & CAN_ERR_MASK;

    snap->canErrors++;
    snap->lastCanError = code;
    if (code & CAN_ERR_BUSOFF) {
        snap->state = CAN_BUS_OFF;
        snap->busOffs++;
        invalidate(snap, QUALITY_STALE);
    } else if ((code & CAN_ERR_RESTARTED) ||
               ((code & CAN_ERR_CRTL) && frame->len >= 2 &&
                (frame->data[1] & CAN_ERR_CRTL_RX_OVERFLOW))) {
        invalidate(snap, QUALITY_STALE);
    }
}

void metrics_store_frame(MetricsStore *store, const struct can_frame *frame) {

    metrics_store_frame_at(store, frame, clock_ms(CLOCK_REALTIME));
}

/* Convert the kernel receive time to the local expiry clock once. A paused
 * worker must not publish a backlog as fresh readings after it resumes. */
void metrics_store_frame_at(MetricsStore *store, const struct can_frame *frame,
                            uint64_t receivedMs) {

    BatterySnapshot *snap = &store->snapshot;
    BatteryReading reading = {0};
    BatterySample *sample = NULL;
    TraceEntry *entry = NULL;
    DecodeResult result = DECODE_UNKNOWN;
    uint64_t nowMs = 0;
    uint64_t ageMs = 0;

    pthread_mutex_lock(&store->lock);
    entry = &snap->trace[snap->frames % TRACE_SIZE];
    nowMs = clock_ms(CLOCK_BOOTTIME);
    ageMs = clock_ms(CLOCK_REALTIME) - receivedMs;
    entry->observedMs = receivedMs;
    entry->frame = *frame;
    snap->frames++;
    snap->seq++;

    if (frame->can_id & CAN_ERR_FLAG) {
        can_error(snap, frame);
    } else if (snap->state != CAN_ONLINE) {
        snap->ignored++;
    } else if (ageMs >= snap->maxAgeMs || ageMs > nowMs) {
        snap->delayed++;
    } else {
        result = pylontech_decode(frame, &reading);
        if (result == DECODE_UNSUPPORTED) {
            /* A later common ID cannot turn an unknown dialect into V1.2. */
            snap->unsupported++;
            snap->profileMismatch = true;
            invalidate(snap, QUALITY_UNSUPPORTED);
        } else if (result == DECODE_INVALID) {
            snap->invalid++;
            if (!snap->profileMismatch && reading.group < GROUP_COUNT) {
                snap->samples[reading.group].quality = QUALITY_INVALID;
            }
        } else if (result == DECODE_UNKNOWN || snap->profileMismatch) {
            snap->ignored++;
        } else {
            sample = &snap->samples[reading.group];
            sample->data = reading;
            sample->observedMs = entry->observedMs;
            sample->monotonicMs = nowMs - ageMs;
            sample->quality = QUALITY_VALID;
            snap->accepted++;
        }
    }
    refresh(store);
    pthread_mutex_unlock(&store->lock);
}

void metrics_store_tick(MetricsStore *store) {

    pthread_mutex_lock(&store->lock);
    refresh(store);
    pthread_mutex_unlock(&store->lock);
}

void metrics_store_get(MetricsStore *store, BatterySnapshot *snapshot) {

    pthread_mutex_lock(&store->lock);
    refresh(store);
    *snapshot = store->snapshot;
    pthread_mutex_unlock(&store->lock);
}
