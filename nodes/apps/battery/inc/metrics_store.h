/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#ifndef BATTERY_METRICS_STORE_H
#define BATTERY_METRICS_STORE_H

#include <pthread.h>
#include <stdbool.h>

#include "drv_pylontech.h"

#define TRACE_SIZE 12

typedef enum {
    CAN_OFFLINE,
    CAN_ONLINE,
    CAN_BUS_OFF,
    CAN_STOPPED
} CanState;

typedef enum {
    QUALITY_UNKNOWN,
    QUALITY_VALID,
    QUALITY_INVALID,
    QUALITY_STALE,
    QUALITY_UNSUPPORTED
} Quality;

typedef struct {
    BatteryReading data;
    Quality quality;
    uint64_t observedMs;
    uint64_t monotonicMs;
} BatterySample;

typedef struct {
    uint64_t observedMs;
    struct can_frame frame;
} TraceEntry;

typedef struct {
    BatterySample samples[GROUP_COUNT];
    TraceEntry trace[TRACE_SIZE];
    uint64_t frames;
    uint64_t accepted;
    uint64_t invalid;
    uint64_t ignored;
    uint64_t unsupported;
    uint64_t delayed;
    uint64_t canErrors;
    uint64_t busOffs;
    uint64_t session;
    uint64_t seq;
    uint64_t nowMs;
    uint64_t openedMs;
    uint32_t maxAgeMs;
    uint32_t alarms;
    uint32_t lastCanError;
    int linkError;
    CanState state;
    bool profileMismatch;
} BatterySnapshot;

/* A sink only enqueues transitions. It must never do I/O on this thread. */
typedef void (*AlarmSink)(void *context, uint32_t changed, uint32_t active);

typedef struct {
    pthread_mutex_t lock;
    BatterySnapshot snapshot;
    AlarmSink sink;
    void *context;
} MetricsStore;

int metrics_store_init(MetricsStore *store, uint32_t maxAgeMs,
                       AlarmSink sink, void *context);
void metrics_store_free(MetricsStore *store);
void metrics_store_link(MetricsStore *store, CanState state, int errorNumber);
void metrics_store_frame(MetricsStore *store, const struct can_frame *frame);
void metrics_store_frame_at(MetricsStore *store, const struct can_frame *frame,
                            uint64_t receivedMs);
void metrics_store_tick(MetricsStore *store);
void metrics_store_get(MetricsStore *store, BatterySnapshot *snapshot);

#endif
