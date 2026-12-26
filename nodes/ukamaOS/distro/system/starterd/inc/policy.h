/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#pragma once

#include <stdbool.h>
#include <jansson.h>

#include "config.h"

#define DEFAULT_RESTARTS 3
#define MAX_RESTARTS     10
#define MAX_OBSERVE_SEC  86400

typedef enum {
    RECOVERY_NEVER,
    RECOVERY_AFTER_UPDATE,
    RECOVERY_ALWAYS
} RecoveryMode;

typedef struct {
    bool enabled;
    int intervalSec;
    unsigned failureThreshold;
    int maxRestarts;
    bool limitRestarts;
    RecoveryMode recoveryMode;
} HealthPolicy;

typedef struct {
    bool enabled;
    int trialSec;
    int observeSec;
    bool rollback;
    bool requireBackend;
} UpdatePolicy;

typedef struct App App;

bool policy_load(const Config *config, App *app, json_t *entry);
bool policy_can_recover(const App *app, bool afterUpdate);
json_t *policy_json(const App *app);
