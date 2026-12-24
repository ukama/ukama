/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#pragma once

#include <stdbool.h>
#include <pthread.h>
#include <time.h>
#include <jansson.h>

#include "space.h"

typedef struct {
    pthread_mutex_t mutex;
    json_t *snapshot;
    json_int_t progress;
    json_int_t trial;
    bool completed;
    bool trialChecked;
    char reason[65];
} Health;

bool health_init(Health *health, Space *spaces);
void health_destroy(Health *health);
void health_bind(Health *health);
bool health_trial(Health *health);
void health_progress(void);
void health_publish(Health *health, Space *spaces, bool completed);
void health_request(Health *health, const char *space, const char *app);
json_t *health_status(Health *health, json_t *meta);
time_t health_now(void);
