/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "alarms.h"
#include "snapshot.h"
#include "web_client.h"

#include "usys_log.h"

static SwitchAlarm *find_alarm(SwitchdContext *ctx,
                               SwitchdAlarmCode code,
                               const char *resource) {
    size_t i;

    for (i = 0; i < ctx->alarmCount; i++) {
        if (ctx->alarms[i].code == code &&
            strcmp(ctx->alarms[i].resource, resource) == 0) {
            return &ctx->alarms[i];
        }
    }

    return NULL;
}

static void upsert_alarm(SwitchdContext *ctx,
                         SwitchdAlarmCode code,
                         SwitchdAlarmSeverity severity,
                         const char *resource,
                         const char *text,
                         bool active) {
    SwitchAlarm *alarm;
    time_t now;

    if (ctx == NULL || resource == NULL || text == NULL) {
        return;
    }

    now = time(NULL);
    alarm = find_alarm(ctx, code, resource);

    if (alarm == NULL) {
        if (ctx->alarmCount >= (sizeof(ctx->alarms) /
                                sizeof(ctx->alarms[0]))) {
            return;
        }

        alarm = &ctx->alarms[ctx->alarmCount++];
        memset(alarm, 0, sizeof(*alarm));

        alarm->code = code;
        snprintf(alarm->resource, sizeof(alarm->resource), "%s", resource);
        alarm->firstSeen = now;

        /*
         * First healthy observation should not emit a clear.
         * Only emit clears after the alarm was previously active.
         */
        alarm->active = active;
        alarm->latched = !active;
    }

    alarm->severity = severity;
    snprintf(alarm->text, sizeof(alarm->text), "%s", text);
    alarm->lastSeen = now;

    if (active && !alarm->active) {
        alarm->active = true;
        alarm->latched = false;
    } else if (!active && alarm->active) {
        alarm->active = false;
        alarm->latched = false;
    }
}

static void maybe_send_alarm(SwitchdContext *ctx, SwitchAlarm *alarm) {

    if (ctx == NULL || alarm == NULL || alarm->latched) {
        return;
    }

    if (web_client_notify_alarm(&ctx->config,
                                alarm,
                                !alarm->active) == SWITCHD_OK) {
        alarm->latched = true;
        alarm->lastSent = time(NULL);
        return;
    }

    usys_log_error("Failed to send alarm %d for %s",
                   alarm->code,
                   alarm->resource);
}

static void scan_port(SwitchdContext *view, const SwitchPortState *port) {

    char resource[32] = {0};
    char text[128] = {0};
    uint32_t valid = port->quality.valid;
    uint32_t link = SWITCH_PORT_ADMIN | SWITCH_PORT_LINK;
    uint32_t poe = SWITCH_PORT_POE_SUPPORT | SWITCH_PORT_POE_ADMIN |
                   SWITCH_PORT_POE_OPER;

    snprintf(resource, sizeof(resource), "port%u", port->id);
    if ((valid & link) == link) {
        snprintf(text, sizeof(text), "Port %u link is down", port->id);
        upsert_alarm(view, SWITCHD_ALARM_PORT_LINK_DOWN,
                     SWITCHD_ALARM_SEV_WARNING, resource, text,
                     port->present && port->adminUp && !port->linkUp &&
                     view->config.strictLinkAlarms);
    }

    if ((valid & poe) == poe) {
        snprintf(text, sizeof(text), "Port %u PoE is off", port->id);
        upsert_alarm(view, SWITCHD_ALARM_PORT_POE_OFF,
                     SWITCHD_ALARM_SEV_WARNING, resource, text,
                     port->poeSupported && port->poeEnabled &&
                     !port->poeOperational);

        /* No reading is not evidence that an earlier fault cleared. */
        if (port->fault[0] || port->poeOperational) {
            upsert_alarm(view, SWITCHD_ALARM_PORT_POE_FAULT,
                         SWITCHD_ALARM_SEV_CRITICAL, resource,
                         port->fault[0] ? port->fault : "Port PoE fault",
                         port->fault[0] != '\0');
        }
    }
}

static void publish_alarms(SwitchdContext *ctx, const SwitchdContext *view) {

    pthread_mutex_lock(&ctx->stateMutex);
    ctx->alarmCount = view->alarmCount;
    memcpy(ctx->alarms, view->alarms, view->alarmCount * sizeof(*ctx->alarms));
    pthread_mutex_unlock(&ctx->stateMutex);
}

int alarms_scan(SwitchdContext *ctx) {

    SwitchdContext *view = NULL;
    uint32_t i = 0;

    if (!ctx) {
        return SWITCHD_ERR_INVAL;
    }

    /* Only the scan worker owns alarm transitions. GETs copy the published
     * list under stateMutex and never wait for the notification service. */
    pthread_mutex_lock(&ctx->alarmMutex);
    view = snapshot_read(ctx);
    if (!view) {
        pthread_mutex_unlock(&ctx->alarmMutex);
        return SWITCHD_ERR_NOMEM;
    }

    upsert_alarm(view, SWITCHD_ALARM_SWITCH_UNREACHABLE,
                 SWITCHD_ALARM_SEV_CRITICAL, "switch",
                 "Switch is unreachable", !view->info.reachable);

    if (view->kpis.quality.valid & SWITCH_KPI_SYSTEM_TEMP) {
        upsert_alarm(view, SWITCHD_ALARM_HIGH_SYSTEM_TEMP,
                     SWITCHD_ALARM_SEV_WARNING, "system",
                     "System temperature above threshold",
                     view->kpis.systemTemperatureC > 70.0);
    }
    if (view->kpis.quality.valid & SWITCH_KPI_AMBIENT_TEMP) {
        upsert_alarm(view, SWITCHD_ALARM_HIGH_AMBIENT_TEMP,
                     SWITCHD_ALARM_SEV_WARNING, "ambient",
                     "Ambient temperature above threshold",
                     view->kpis.ambientTemperatureC > 60.0);
    }

    for (i = 0; i < view->portCount; i++) {
        scan_port(view, &view->ports[i]);
    }

    upsert_alarm(view, SWITCHD_ALARM_FIRMWARE_FAILED,
                 SWITCHD_ALARM_SEV_CRITICAL, "firmware",
                 view->fw.detail[0] ? view->fw.detail : "Firmware update failed",
                 view->fw.state == SWITCHD_FW_FAILED ||
                 view->fw.state == SWITCHD_FW_UNCERTAIN);

    publish_alarms(ctx, view);
    for (i = 0; i < view->alarmCount; i++) {
        maybe_send_alarm(view, &view->alarms[i]);
    }
    publish_alarms(ctx, view);
    free(view);
    pthread_mutex_unlock(&ctx->alarmMutex);
    return SWITCHD_OK;
}
