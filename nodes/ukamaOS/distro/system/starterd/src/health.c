/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>

#include "bootctl.h"
#include "health.h"
#include "jserdes.h"
#include "usys_log.h"

/* Only the supervisor binds a counter. HTTP and readiness cannot feed it. */
static _Thread_local Health *owner = NULL;

time_t health_now(void) {

    struct timespec now = {0};

    if (clock_gettime(CLOCK_MONOTONIC, &now)) {
        return 0;
    }

    return now.tv_sec;
}

bool health_init(Health *health, Space *spaces) {

    if (pthread_mutex_init(&health->mutex, NULL)) {
        return false;
    }

    health->snapshot = jserdes_status_json(spaces);
    if (!health->snapshot) {
        pthread_mutex_destroy(&health->mutex);
        return false;
    }
    return true;
}

void health_destroy(Health *health) {

    json_decref(health->snapshot);
    pthread_mutex_destroy(&health->mutex);
}

void health_bind(Health *health) {

    owner = health;
}

void health_progress(void) {

    if (!owner) {
        return;
    }

    pthread_mutex_lock(&owner->mutex);
    owner->progress++;
    pthread_mutex_unlock(&owner->mutex);
}

/* Read only. DEV01 checks the running root and Linux boot ID. */
bool health_trial(Health *health) {

    BootState boot = {0};

    if (health->trialChecked && !health->trial) {
        return false;
    }

    /* Stop enforcing the repaired version once healthd confirms A.
     * A transient read failure must not relax an existing trial.
     */
    if (health->trial) {
        if (!health->completed || bootctl_status(&boot) ||
            boot.current != 'A' || boot.mode != BOOT_CONFIRMED ||
            boot.repair != (uint64_t)health->trial) {
            return true;
        }
        pthread_mutex_lock(&health->mutex);
        health->trial = 0;
        pthread_mutex_unlock(&health->mutex);
        return false;
    }

    if (bootctl_status(&boot)) {
        if (errno != EAGAIN && errno != EINTR && errno != ESTALE) {
            health->trialChecked = true;
        }
        return false;
    }

    health->trialChecked = true;
    if (boot.current != 'A' || boot.mode != BOOT_TRIAL ||
        boot.repair > INT64_MAX) {
        return false;
    }

    pthread_mutex_lock(&health->mutex);
    health->completed = false;
    health->trial = (json_int_t)boot.repair;
    pthread_mutex_unlock(&health->mutex);
    return true;
}

/* Build the app list on its owning thread, outside the reader lock. */
void health_publish(Health *health, Space *spaces, bool completed) {

    json_t *snapshot = jserdes_status_json(spaces);
    json_t *old = NULL;

    pthread_mutex_lock(&health->mutex);
    old = health->snapshot;
    health->snapshot = snapshot;
    health->completed = completed && !health->reason[0] && snapshot;
    health->progress++;
    pthread_mutex_unlock(&health->mutex);

    json_decref(old);
}

void health_request(Health *health, const char *space, const char *app) {

    int size = 0;

    pthread_mutex_lock(&health->mutex);
    if (!health->reason[0]) {
        size = snprintf(health->reason, sizeof(health->reason),
                        "app:%s:%s", space, app);
        if (size < 0 || (size_t)size >= sizeof(health->reason)) {
            snprintf(health->reason, sizeof(health->reason), "app-failed");
        }
        health->completed = false;
    }
    pthread_mutex_unlock(&health->mutex);

    usys_log_error("health: local recovery exhausted for %s/%s", space, app);
}

json_t *health_status(Health *health, json_t *meta) {

    json_t *root = NULL;
    json_t *fields = NULL;
    json_int_t repair = 0;

    pthread_mutex_lock(&health->mutex);
    if (health->completed) {
        repair = health->trial;
    }
    fields = json_pack("{s:i,s:I,s:b,s:b,s:s,s:I}",
                       "pid", (int)getpid(),
                       "supervisorProgress", health->progress,
                       "bootCompleted", health->completed,
                       "recoveryRequired", health->reason[0] != '\0',
                       "recoveryReason", health->reason,
                       "repairId", repair);
    if (fields && !json_object_update(meta, fields) && health->snapshot) {
        root = json_deep_copy(health->snapshot);
    }
    pthread_mutex_unlock(&health->mutex);

    json_decref(fields);
    return root;
}
