/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "driver.h"
#include "snapshot.h"
#include "utils.h"

/* These buffers never contain a mutex or point into the live port array. */
typedef struct {
    SwitchInfo info;
    SwitchCapabilities caps;
    SwitchKpis kpis;
    SwitchPortState ports[SWITCHD_MAX_PORTS];
    uint32_t count;
    SwitchSnapshot meta;
} PollBatch;

static uint64_t max_age(int intervalSec) {

    return (uint64_t)(intervalSec > 0 ? intervalSec : 1) * 3000ULL;
}

static void read_id(const char *path, char *dst, size_t size) {

    FILE *fp = fopen(path, "r");

    if (fp) {
        if (fgets(dst, (int)size, fp)) {
            dst[strcspn(dst, "\r\n")] = '\0';
        }
        fclose(fp);
    }
}

void snapshot_init(SwitchdContext *ctx) {

    SwitchSnapshot *meta = &ctx->snapshot;

    *meta = (SwitchSnapshot){0};
    meta->info.maxAgeMs = max_age(ctx->config.pollInfoSec);
    meta->kpis.maxAgeMs = max_age(ctx->config.pollKpisSec);
    meta->ports.maxAgeMs = max_age(ctx->config.pollStatusSec);
    meta->info.result = SWITCHD_ERR_STATE;
    meta->kpis.result = SWITCHD_ERR_STATE;
    meta->ports.result = SWITCHD_ERR_STATE;
    meta->probeResult = SWITCHD_ERR_STATE;
    read_id("/proc/sys/kernel/random/boot_id", meta->bootId,
            sizeof(meta->bootId));
    read_id("/proc/sys/kernel/random/uuid", meta->instanceId,
            sizeof(meta->instanceId));
    if (!meta->instanceId[0]) {
        snprintf(meta->instanceId, sizeof(meta->instanceId), "%ld-%llu-%llu",
                 (long)getpid(), (unsigned long long)realtime_msec(),
                 (unsigned long long)monotonic_msec());
    }
}

static uint64_t sample_age(uint64_t nowMs, uint64_t monoMs) {

    return nowMs >= monoMs ? nowMs - monoMs : UINT64_MAX;
}

static bool group_fresh(const SwitchPollGroup *group, uint64_t nowMs) {

    return group->result == SWITCHD_OK && group->observedMs &&
           sample_age(nowMs, group->monoMs) < group->maxAgeMs;
}

static void age_group(SwitchPollGroup *group, uint64_t nowMs) {

    group->ageMs = group->observedMs ?
                   sample_age(nowMs, group->monoMs) : UINT64_MAX;
    group->fresh = group_fresh(group, nowMs);
}

static void expire_fields(SwitchReadQuality *quality,
                          const SwitchPollGroup *group, uint64_t nowMs) {

    unsigned int i = 0;
    uint32_t bit = 0;

    for (i = 0; i < SWITCHD_FIELD_COUNT; i++) {
        bit = 1U << i;
        if (!(quality->valid & bit)) {
            continue;
        }
        if (!group->fresh || !quality->lastGood[i].observedMs ||
            sample_age(nowMs, quality->lastGood[i].monoMs) >= group->maxAgeMs) {
            quality->valid &= ~bit;
            quality->stale |= bit;
        }
    }
}

static SwitchSignal signal_state(const SwitchReadQuality *quality,
                                 const SwitchPollGroup *group,
                                 uint32_t field, uint64_t nowMs) {

    unsigned int index = field_index(field);
    SwitchSignal signal = {
        .quality = "unknown",
        .ageMs = UINT64_MAX,
        .maxAgeMs = group->maxAgeMs
    };

    if (index >= SWITCHD_FIELD_COUNT || field != (1U << index)) {
        return signal;
    }

    signal.observedMs = quality->lastGood[index].observedMs;
    if (signal.observedMs) {
        signal.ageMs = sample_age(nowMs, quality->lastGood[index].monoMs);
    }
    if (quality->unsupported & field) {
        signal.quality = "unsupported";
    } else if (quality->invalid & field) {
        signal.quality = "invalid";
    } else if (quality->stale & field) {
        signal.quality = "stale";
    } else if (quality->valid & field) {
        signal.quality = "valid";
    }

    return signal;
}

SwitchSignal snapshot_kpi(const SwitchdContext *view, SwitchKpiField field) {

    return signal_state(&view->kpis.quality, &view->snapshot.kpis,
                        field, view->snapshot.nowMs);
}

SwitchSignal snapshot_port(const SwitchdContext *view,
                           const SwitchPortState *port, SwitchPortField field) {

    const SwitchPollGroup *group = &view->snapshot.ports;

    if (!field) {
        return (SwitchSignal){
            .quality = group->fresh ? "valid" :
                       group->result == SWITCHD_OK ? "stale" : "unknown",
            .observedMs = group->observedMs,
            .ageMs = group->ageMs,
            .maxAgeMs = group->maxAgeMs
        };
    }

    return signal_state(&port->quality, group, field, view->snapshot.nowMs);
}

/* A complete status read does not require a load on every powered jack. */
bool snapshot_ready(const SwitchdContext *ctx, uint64_t nowMs) {

    const SwitchSnapshot *meta = &ctx->snapshot;
    const SwitchPortState *port = NULL;
    uint32_t required = SWITCH_KPI_POE_TOTAL | SWITCH_KPI_POE_BUDGET;
    uint32_t i = 0;

    if (!ctx->info.reachable || !ctx->info.softwareVersion[0] ||
        !group_fresh(&meta->info, nowMs) ||
        !group_fresh(&meta->kpis, nowMs) ||
        !group_fresh(&meta->ports, nowMs) ||
        !ctx->portCount || ctx->info.portCount != ctx->portCount ||
        (ctx->kpis.quality.valid & required) != required) {
        return false;
    }

    for (i = 0; i < ctx->portCount; i++) {
        port = &ctx->ports[i];
        required = SWITCH_PORT_ADMIN | SWITCH_PORT_LINK;
        if (port->id <= 8 || port->poeSupported) {
            required |= SWITCH_PORT_POE_SUPPORT;
        }
        if (port->poeSupported) {
            required |= SWITCH_PORT_POE_ADMIN | SWITCH_PORT_POE_OPER;
        }
        if (!port->present || (port->quality.valid & required) != required) {
            return false;
        }
    }
    return true;
}

static void evaluate_view(SwitchdContext *view) {

    SwitchSnapshot *meta = &view->snapshot;
    uint32_t i = 0;

    age_group(&meta->info, meta->nowMs);
    age_group(&meta->kpis, meta->nowMs);
    age_group(&meta->ports, meta->nowMs);
    expire_fields(&view->kpis.quality, &meta->kpis, meta->nowMs);
    for (i = 0; i < view->portCount; i++) {
        expire_fields(&view->ports[i].quality, &meta->ports, meta->nowMs);
    }

    if (!meta->info.fresh && !meta->kpis.fresh && !meta->ports.fresh) {
        view->info.reachable = false;
    }
    if (view->state == SWITCHD_STATE_READY ||
        view->state == SWITCHD_STATE_DEGRADED) {
        view->state = snapshot_ready(view, meta->nowMs) ?
                      SWITCHD_STATE_READY : SWITCHD_STATE_DEGRADED;
    }
}

static SwitchdContext *copy_view(SwitchdContext *ctx, bool withPolicy) {

    SwitchdContext *view = NULL;

    if (!ctx) {
        return NULL;
    }
    view = calloc(1, sizeof(*view));
    if (!view) {
        return NULL;
    }

    if (withPolicy) {
        pthread_mutex_lock(&ctx->policyMutex);
        view->policy = ctx->policy;
        pthread_mutex_unlock(&ctx->policyMutex);
    }

    /* Copy data only. Never copy a live pthread lock or hold it over I/O. */
    pthread_mutex_lock(&ctx->stateMutex);
    view->snapshot = ctx->snapshot;
    view->snapshot.nowMs = monotonic_msec();
    view->config = ctx->config;
    view->driver = ctx->driver;
    view->state = ctx->state;
    view->pollerRunning = ctx->pollerRunning;
    view->caps = ctx->caps;
    view->info = ctx->info;
    view->kpis = ctx->kpis;
    view->portCount = ctx->portCount;
    memcpy(view->ports, ctx->ports, view->portCount * sizeof(*view->ports));
    view->op = ctx->op;
    view->fw = ctx->fw;
    view->alarmCount = ctx->alarmCount;
    memcpy(view->alarms, ctx->alarms, view->alarmCount * sizeof(*view->alarms));
    pthread_mutex_unlock(&ctx->stateMutex);

    evaluate_view(view);
    return view;
}

SwitchdContext *snapshot_read(SwitchdContext *ctx) {

    return copy_view(ctx, false);
}

SwitchdContext *snapshot_read_policy(SwitchdContext *ctx) {

    return copy_view(ctx, true);
}

static void begin_read(SwitchPollGroup *stage) {

    stage->monoMs = monotonic_msec();
    stage->attemptedMs = realtime_msec();
}

static void publish_group(SwitchPollGroup *group, const SwitchPollGroup *stage) {

    group->attempts++;
    group->attemptedMs = stage->attemptedMs;
    group->result = stage->result;
    if (stage->result == SWITCHD_OK) {
        group->successes++;
        /* Use the start of the read as a conservative group timestamp. */
        group->observedMs = stage->attemptedMs;
        group->monoMs = stage->monoMs;
    }
}

/* Preserve times for diagnostics only. Never carry a value or validity bit. */
static void merge_times(SwitchReadQuality *next, const SwitchReadQuality *old,
                        const SwitchPollGroup *group) {

    unsigned int i = 0;

    for (i = 0; i < SWITCHD_FIELD_COUNT; i++) {
        if (!(next->valid & (1U << i))) {
            if (old) {
                next->lastGood[i] = old->lastGood[i];
            }
        } else if (!next->lastGood[i].observedMs) {
            next->lastGood[i].observedMs = group->observedMs;
            next->lastGood[i].monoMs = group->monoMs;
        }
    }
}

static void publish_ports(SwitchdContext *ctx, PollBatch *batch) {

    SwitchPortState *port = NULL;
    const SwitchReadQuality *old = NULL;
    uint32_t i = 0;
    uint32_t j = 0;

    publish_group(&ctx->snapshot.ports, &batch->meta.ports);
    if (batch->meta.ports.result != SWITCHD_OK) {
        for (i = 0; i < ctx->portCount; i++) {
            ctx->ports[i].quality.valid = 0;
            ctx->ports[i].quality.invalid = 0;
            ctx->ports[i].rawValid = 0;
        }
        return;
    }
    for (i = 0; i < batch->count; i++) {
        port = &batch->ports[i];
        old = NULL;
        for (j = 0; j < ctx->portCount; j++) {
            if (port->id == ctx->ports[j].id) {
                old = &ctx->ports[j].quality;
                break;
            }
        }
        merge_times(&port->quality, old, &ctx->snapshot.ports);
    }
    ctx->portCount = batch->count;
    memcpy(ctx->ports, batch->ports, batch->count * sizeof(*ctx->ports));
}

static void forget_samples(SwitchPollGroup *group) {

    group->result = SWITCHD_ERR_STATE;
    group->attemptedMs = 0;
    group->observedMs = 0;
    group->monoMs = 0;
}

static void update_identity(SwitchdContext *ctx, const SwitchInfo *info) {

    SwitchSnapshot *meta = &ctx->snapshot;

    if (!info->serial[0]) {
        return;
    }
    if (meta->lastSerial[0] && strcmp(info->serial, meta->lastSerial) != 0) {
        /* Preserve poll counters, never data from a different unit. */
        forget_samples(&meta->ports);
        forget_samples(&meta->kpis);
        ctx->portCount = 0;
        ctx->kpis = (SwitchKpis){0};
    }
    snprintf(meta->lastSerial, sizeof(meta->lastSerial), "%s", info->serial);
}

static int publish_batch(SwitchdContext *ctx, PollBatch *batch,
                         unsigned int groups) {

    SwitchSnapshot *meta = &ctx->snapshot;
    int ret = SWITCHD_OK;
    bool reached = false;
    int failures = ctx->info.pollFailures;

    if (groups & SWITCH_POLL_INFO) {
        publish_group(&meta->info, &batch->meta.info);
        if (meta->info.result == SWITCHD_OK) {
            update_identity(ctx, &batch->info);
            ctx->info = batch->info;
            ctx->caps = batch->caps;
            reached = true;
        } else {
            ret = meta->info.result;
        }
    }

    if (groups & SWITCH_POLL_KPIS) {
        publish_group(&meta->kpis, &batch->meta.kpis);
        if (meta->kpis.result == SWITCHD_OK) {
            reached = true;
        } else {
            ret = meta->kpis.result;
            batch->kpis.quality.valid = 0;
            batch->kpis.updatedAt = ctx->kpis.updatedAt;
        }
        merge_times(&batch->kpis.quality, &ctx->kpis.quality, &meta->kpis);
        ctx->kpis = batch->kpis;
    }

    if (groups & SWITCH_POLL_PORTS) {
        publish_ports(ctx, batch);
        if (meta->ports.result == SWITCHD_OK) {
            reached = true;
        } else {
            ret = meta->ports.result;
        }
    }

    meta->seq++;
    ctx->info.reachable = reached;
    if (ret == SWITCHD_OK) {
        ctx->info.pollFailures = 0;
    } else {
        ctx->info.pollFailures = failures < INT_MAX ? failures + 1 : failures;
    }
    if (ctx->state == SWITCHD_STATE_INIT ||
        ctx->state == SWITCHD_STATE_DEGRADED ||
        ctx->state == SWITCHD_STATE_READY) {
        ctx->state = snapshot_ready(ctx, monotonic_msec()) ?
                     SWITCHD_STATE_READY : SWITCHD_STATE_DEGRADED;
    }
    return ret;
}

static void check_number(SwitchKpis *kpis, uint32_t field, double value) {

    if ((kpis->quality.valid & field) && !isfinite(value)) {
        kpis->quality.valid &= ~field;
        kpis->quality.invalid |= field;
    }
}

static int check_kpis(SwitchKpis *kpis, int ret) {

    if (ret != SWITCHD_OK) {
        return ret;
    }

    check_number(kpis, SWITCH_KPI_POE_TOTAL, kpis->poeTotalPowerWatts);
    check_number(kpis, SWITCH_KPI_POE_BUDGET, kpis->poeMaxPowerWatts);
    check_number(kpis, SWITCH_KPI_SYSTEM_TEMP, kpis->systemTemperatureC);
    check_number(kpis, SWITCH_KPI_AMBIENT_TEMP, kpis->ambientTemperatureC);
    check_number(kpis, SWITCH_KPI_SYSTEM_POWER, kpis->systemPowerWatts);
    check_number(kpis, SWITCH_KPI_INPUT_VOLTAGE, kpis->inputVoltage);
    check_number(kpis, SWITCH_KPI_SYSTEM_CURRENT, kpis->systemCurrentAmps);
    return kpis->quality.valid ? SWITCHD_OK : SWITCHD_ERR_PROTOCOL;
}

int snapshot_refresh(SwitchdContext *ctx, unsigned int groups) {

    PollBatch *batch = NULL;
    SwitchDriverOps *ops = NULL;
    SwitchSnapshot *meta = NULL;
    int ret = SWITCHD_OK;

    if (!ctx || !ctx->driver || !groups || (groups & ~SWITCH_POLL_ALL)) {
        return SWITCHD_ERR_INVAL;
    }

    batch = calloc(1, sizeof(*batch));
    if (!batch) {
        return SWITCHD_ERR_NOMEM;
    }
    meta = &batch->meta;
    ops = &ctx->driver->ops;

    /* Serialize device I/O through publication so a late read cannot win. */
    pthread_mutex_lock(&ctx->driverMutex);
    if (groups & SWITCH_POLL_KPIS) {
        begin_read(&meta->kpis);
        ret = ops->refresh_kpis(ctx, &batch->kpis);
        meta->kpis.result = check_kpis(&batch->kpis, ret);
    }
    if (groups & SWITCH_POLL_INFO) {
        begin_read(&meta->info);
        ret = ops->refresh_info(ctx, &batch->info, &batch->caps);
        if (ret == SWITCHD_OK && (!batch->info.portCount ||
                                  batch->info.portCount > SWITCHD_MAX_PORTS)) {
            ret = SWITCHD_ERR_PROTOCOL;
        }
        meta->info.result = ret;
    }
    if (groups & SWITCH_POLL_PORTS) {
        begin_read(&meta->ports);
        ret = ops->refresh_ports(ctx, batch->ports, &batch->count);
        if (ret == SWITCHD_OK && (!batch->count ||
                                  batch->count > SWITCHD_MAX_PORTS)) {
            ret = SWITCHD_ERR_PROTOCOL;
        }
        meta->ports.result = ret;
    }

    pthread_mutex_lock(&ctx->stateMutex);
    ret = publish_batch(ctx, batch, groups);
    pthread_mutex_unlock(&ctx->stateMutex);
    pthread_mutex_unlock(&ctx->driverMutex);
    free(batch);
    return ret;
}
