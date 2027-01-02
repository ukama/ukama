/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <stdio.h>
#include <string.h>
#include <math.h>
#include <sys/time.h>

#include "metrics_store.h"
#include "time_util.h"
#include "usys_log.h"

int metrics_store_init(MetricsStore *store) {
    if (!store) return -1;

    memset(store, 0, sizeof(*store));

    store->snapshot.efficiency_pct = NAN;
    store->snapshot.data.batt_soc_pct  = -1;
    store->snapshot.data.temperature_c = NAN;

    if (pthread_mutex_init(&store->lock, NULL) != 0) {
        usys_log_error("metrics_store: mutex init failed");
        return -1;
    }

    for (int i = 0; i < ALARM_MAX; i++) {
        store->snapshot.alarms[i].type = (AlarmType)i;
        store->snapshot.alarms[i].active = false;
        store->snapshot.alarms[i].severity = SEVERITY_OK;
    }

    store->snapshot.overall_severity = SEVERITY_OK;
    store->snapshot.comm_healthy = false;

    usys_log_debug("metrics_store: initialized");
    return 0;
}

void metrics_store_free(MetricsStore *store) {
    if (!store) return;
    pthread_mutex_destroy(&store->lock);
}

bool field_is_fresh(const ControllerData *data, ControllerField field,
                    uint64_t nowMs) {

    const FieldStamp *stamp = &data->fields[field];

    return data->comm_ok && stamp->valid && nowMs >= stamp->monotonicMs &&
           nowMs - stamp->monotonicMs < CONTROLLER_MAX_AGE_MS;
}

static bool fresh_stamp(const FieldStamp *stamp, uint64_t nowMs) {

    return stamp->valid && nowMs >= stamp->monotonicMs &&
           nowMs - stamp->monotonicMs < CONTROLLER_MAX_AGE_MS;
}

bool firmware_identity_fresh(const MetricsSnapshot *snap) {

    uint64_t nowMs = time_monotonic_ms();
    const ControllerData *data = NULL;
    int i = 0;

    if (!snap || !snap->connectionId || snap->linkState != LINK_ONLINE) {
        return false;
    }

    data = &snap->data;
    if (!data->comm_ok || !data->product_id[0] || !data->serial[0] ||
        !data->firmware[0] || !fresh_stamp(&data->pidStamp, nowMs) ||
        !fresh_stamp(&data->serialStamp, nowMs) ||
        !fresh_stamp(&data->firmwareStamp, nowMs)) {
        return false;
    }

    for (i = 0; i < FIELD_COUNT; i++) {
        if (i != FIELD_YIELD_TOTAL && i != FIELD_YIELD_TODAY &&
            field_is_fresh(data, i, nowMs)) {
            return true;
        }
    }
    return false;
}

/* Keep the last strings for DEV-05 diagnostics, never as live evidence. */
static void invalidate_session(MetricsSnapshot *snap) {

    snap->data.comm_ok = false;
    snap->comm_healthy = false;
    snap->data.pidStamp.valid = false;
    snap->data.serialStamp.valid = false;
    snap->data.firmwareStamp.valid = false;
    snap->efficiency_pct = NAN;
}

void metrics_store_maintenance(MetricsStore *store) {

    MetricsSnapshot *snap = &store->snapshot;

    pthread_mutex_lock(&store->lock);
    invalidate_session(snap);
    snap->linkState = LINK_MAINTENANCE;
    snap->device[0] = '\0';
    snap->lastError[0] = '\0';
    pthread_mutex_unlock(&store->lock);
}

static double conversion_efficiency(const ControllerData *data) {

    const FieldStamp *voltage = &data->fields[FIELD_VOLTAGE];
    const FieldStamp *current = &data->fields[FIELD_CURRENT];
    const FieldStamp *power = &data->fields[FIELD_PV_POWER];
    double outputWatts = 0.0;

    if (!voltage->valid || !current->valid || !power->valid ||
        voltage->frame != current->frame || voltage->frame != power->frame ||
        data->pv_power_w <= 0 || data->batt_voltage_v <= 0 ||
        data->batt_current_a < 0) {
        return NAN;
    }

    outputWatts = data->batt_voltage_v * data->batt_current_a;
    return 100.0 * outputWatts / data->pv_power_w;
}

void metrics_store_update(MetricsStore *store, const ControllerData *data) {

    MetricsSnapshot *snap = NULL;
    int i = 0;

    if (!store || !data) {
        return;
    }

    if (!data->comm_ok) {
        metrics_store_set_error(store, LINK_STALE, "Invalid controller sample");
        return;
    }

    pthread_mutex_lock(&store->lock);

    snap = &store->snapshot;
    if (!snap->data.comm_ok && snap->lastGoodMonoMs) {
        snap->reconnects++;
    }
    snap->data = *data;
    snap->linkState = LINK_ONLINE;
    snap->lastError[0] = '\0';
    snap->total_samples++;
    snap->lastAttemptMs = time_now_ms();
    snap->last_successful_read_ms = data->lastFrameMs;
    for (i = 0; i < FIELD_COUNT; i++) {
        if (data->fields[i].valid && data->fields[i].frame == data->frame) {
            snap->lastGoodMonoMs = data->fields[i].monotonicMs;
            break;
        }
    }
    snap->consecutive_errors = 0;
    snap->comm_healthy = true;
    snap->efficiency_pct = conversion_efficiency(data);

    pthread_mutex_unlock(&store->lock);
}

void metrics_store_opened(MetricsStore *store, const char *device) {

    MetricsSnapshot *snap = &store->snapshot;

    pthread_mutex_lock(&store->lock);
    invalidate_session(snap);
    snap->connectionId++;
    snap->linkState = LINK_VERIFYING;
    snap->lastError[0] = '\0';
    snprintf(snap->device, sizeof(snap->device), "%s", device);
    pthread_mutex_unlock(&store->lock);
}

void metrics_store_set_error(MetricsStore *store, LinkState state,
                             const char *message) {

    MetricsSnapshot *snap = NULL;

    if (!store) {
        return;
    }

    pthread_mutex_lock(&store->lock);
    snap = &store->snapshot;
    snap->linkState = state;
    if (state == LINK_OFFLINE || state == LINK_IDENTITY_MISMATCH) {
        snap->device[0] = '\0';
    }
    snprintf(snap->lastError, sizeof(snap->lastError), "%s",
             message ? message : "Unknown error");
    snap->lastAttemptMs = time_now_ms();
    if (snap->data.comm_ok) {
        /* A fixed UART can lose its peer without the fd disappearing. */
        snap->connectionId++;
    }
    invalidate_session(snap);
    snap->data.comm_errors++;
    snap->consecutive_errors++;
    snap->failed_samples++;
    snap->total_samples++;
    pthread_mutex_unlock(&store->lock);
}

void metrics_store_get(MetricsStore *store, MetricsSnapshot *out) {
    if (!store || !out) return;

    pthread_mutex_lock(&store->lock);
    memcpy(out, &store->snapshot, sizeof(MetricsSnapshot));
    pthread_mutex_unlock(&store->lock);
}

static void update_alarm_summary(MetricsSnapshot *snap) {

    int i = 0;

    snap->overall_severity = SEVERITY_OK;
    snap->active_alarm_count = 0;
    for (i = 0; i < ALARM_MAX; i++) {
        if (snap->alarms[i].active) {
            snap->active_alarm_count++;
            if (snap->alarms[i].severity > snap->overall_severity) {
                snap->overall_severity = snap->alarms[i].severity;
            }
        }
    }
}

/* Only the caller that recorded a transition can enqueue its notification. */
bool metrics_store_set_alarm(MetricsStore *store, AlarmType type,
                             Severity severity, const char *msg) {

    AlarmRecord *alarm = NULL;
    int index = 0;

    if (!store || type <= ALARM_NONE || type >= ALARM_MAX) {
        return false;
    }

    pthread_mutex_lock(&store->lock);
    alarm = &store->snapshot.alarms[type];
    if (alarm->severity == severity) {
        pthread_mutex_unlock(&store->lock);
        return false;
    }

    alarm->type = type;
    alarm->severity = severity;
    alarm->timestamp_ms = time_now_ms();
    alarm->active = severity != SEVERITY_OK;
    snprintf(alarm->message, sizeof(alarm->message), "%s", msg ? msg : "");

    index = store->alarm_history_head;
    store->alarm_history[index] = *alarm;
    store->alarm_history_head = (index + 1) % 64;
    if (store->alarm_history_count < 64) {
        store->alarm_history_count++;
    }
    update_alarm_summary(&store->snapshot);
    pthread_mutex_unlock(&store->lock);

    usys_log_info("metrics_store: %s %s", alarm_type_str(type),
                  severity_str(severity));
    return true;
}

bool metrics_store_clear_alarm(MetricsStore *store, AlarmType type) {

    return metrics_store_set_alarm(store, type, SEVERITY_OK, "Cleared");
}

int metrics_store_get_alarm_history(MetricsStore *store, AlarmRecord *out,
                                    int max_records) {
    if (!store || !out || max_records <= 0) return 0;

    pthread_mutex_lock(&store->lock);

    int count = store->alarm_history_count;
    if (count > max_records) count = max_records;

    /* Copy from circular buffer (newest first) */
    for (int i = 0; i < count; i++) {
        int idx = (store->alarm_history_head - 1 - i + 64) % 64;
        memcpy(&out[i], &store->alarm_history[idx], sizeof(AlarmRecord));
    }

    pthread_mutex_unlock(&store->lock);
    return count;
}

const char *severity_str(Severity sev) {
    switch (sev) {
    case SEVERITY_OK:       return "ok";
    case SEVERITY_WARN:     return "warning";
    case SEVERITY_CRITICAL: return "critical";
    default:                return "unknown";
    }
}

const char *alarm_type_str(AlarmType type) {
    switch (type) {
    case ALARM_NONE:                return "none";
    case ALARM_LOW_BATTERY_VOLTAGE: return "low_battery_voltage";
    case ALARM_HIGH_TEMPERATURE:    return "high_temperature";
    case ALARM_CONTROLLER_FAULT:    return "controller_fault";
    case ALARM_COMMUNICATION_LOST:  return "communication_lost";
    case ALARM_PV_OVERVOLTAGE:      return "pv_overvoltage";
    case ALARM_FIRMWARE_REVIEW:    return "firmware_review";
    case ALARM_OVERCURRENT:         return "overcurrent";
    default:                        return "unknown";
    }
}
