/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#include <string.h>

#include "app.h"
#include "policy.h"
#include "usys_log.h"

static const char *const recoveryNames[] = {
    "never", "afterUpdate", "always"
};

static bool read_health(const Config *config, App *app, json_t *object) {

    HealthPolicy *health = &app->health;
    int enabled = 1;
    json_int_t interval = config->readyPollSec;
    json_int_t threshold = 3;
    json_int_t restarts = DEFAULT_RESTARTS;
    const char *mode = "never";
    int i = 0;

    /* Legacy readiness requests monitoring but never authorizes B. */
    if (!object) {
        enabled = app->readinessRequired;
    } else if (json_unpack(object, "{s?:b,s?:I,s?:I,s?:I,s?:s!}",
                           "enabled", &enabled,
                           "intervalSec", &interval,
                           "failureThreshold", &threshold,
                           "maxRestarts", &restarts,
                           "recoveryMode", &mode)) {
        return false;
    }

    if (interval < 1 || interval > 3600 || threshold < 1 || threshold > 100 ||
        restarts < 0 || restarts > MAX_RESTARTS) {
        return false;
    }

    health->enabled = enabled;
    health->intervalSec = interval;
    health->failureThreshold = threshold;
    health->maxRestarts = restarts;
    health->limitRestarts = object && json_object_get(object, "maxRestarts");

    for (i = RECOVERY_NEVER; i <= RECOVERY_ALWAYS; i++) {
        if (!strcmp(mode, recoveryNames[i])) {
            health->recoveryMode = enabled ? i : RECOVERY_NEVER;
            return true;
        }
    }
    return false;
}

static bool read_update(const Config *config, App *app, json_t *object) {

    UpdatePolicy *policy = &app->updatePolicy;
    int enabled = 1;
    int rollback = 1;
    int backend = 0;
    json_int_t trial = config->commitTimeoutSec;
    json_int_t observe = config->observeSec;

    if (object && json_unpack(object, "{s?:b,s?:I,s?:I,s?:b,s?:b!}",
                              "enabled", &enabled,
                              "trialSec", &trial,
                              "observeSec", &observe,
                              "rollback", &rollback,
                              "requireBackend", &backend)) {
        return false;
    }

    /* A trial needs time for two distinct successful samples. */
    if (trial < 3 || trial > 3600 || observe < 1 || observe > MAX_OBSERVE_SEC) {
        return false;
    }

    policy->enabled = enabled;
    policy->trialSec = trial;
    policy->observeSec = observe;
    policy->rollback = rollback;
    policy->requireBackend = backend;
    return true;
}

bool policy_load(const Config *config, App *app, json_t *entry) {

    json_t *health = json_object_get(entry, "health");
    json_t *update = json_object_get(entry, "update");

    if (!read_health(config, app, health)) {
        usys_log_error("manifest: invalid health policy for %s/%s",
                       app->space, app->name);
        return false;
    }

    if (app->health.recoveryMode != RECOVERY_NEVER &&
        (app->port <= 0 || app->port > 65535)) {
        usys_log_error("manifest: missing health port for %s/%s",
                       app->space, app->name);
        return false;
    }

    if (!read_update(config, app, update)) {
        usys_log_error("manifest: invalid update policy for %s/%s",
                       app->space, app->name);
        return false;
    }

    return true;
}

bool policy_can_recover(const App *app, bool afterUpdate) {

    RecoveryMode mode = app->health.recoveryMode;

    return mode == RECOVERY_ALWAYS ||
           (afterUpdate && mode == RECOVERY_AFTER_UPDATE);
}

json_t *policy_json(const App *app) {

    const HealthPolicy *health = &app->health;
    const UpdatePolicy *update = &app->updatePolicy;

    return json_pack("{s:{s:b,s:i,s:i,s:i,s:s},s:{s:b,s:i,s:i,s:b,s:b}}",
                     "health",
                     "enabled", health->enabled,
                     "intervalSec", health->intervalSec,
                     "failureThreshold", (int)health->failureThreshold,
                     "maxRestarts", health->maxRestarts,
                     "recoveryMode", recoveryNames[health->recoveryMode],
                     "update",
                     "enabled", update->enabled,
                     "trialSec", update->trialSec,
                     "observeSec", update->observeSec,
                     "rollback", update->rollback,
                     "requireBackend", update->requireBackend);
}
