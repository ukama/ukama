/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#pragma once

#include <stdbool.h>
#include <stdatomic.h>
#include "health.h"

#include "config.h"
#include "space.h"
#include "actions.h"

struct _u_instance;
typedef struct ReadinessMonitor ReadinessMonitor;

typedef struct StarterContext {
    Config *config;
    Space *spaceList;
    ActionQueue *queue;
    void *supervisor;
    ReadinessMonitor *readiness;
    struct _u_instance *uInstance;

    Health health;
    atomic_bool terminateRequested;
    atomic_bool restartRequested;
    atomic_bool switchRequested;
    atomic_bool updateInProgress;
    atomic_bool bootCompleted;

    atomic_int exitCode;
} StarterContext;

int web_service_update(StarterContext *ctx, json_t *body);
bool web_service_start(StarterContext *ctx);
void web_service_stop(StarterContext *ctx);
