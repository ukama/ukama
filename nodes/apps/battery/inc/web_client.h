/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#ifndef BATTERY_WEB_CLIENT_H
#define BATTERY_WEB_CLIENT_H

#include <pthread.h>
#include <stdatomic.h>

#include "config.h"

#define QUEUE_SIZE 32

typedef struct {
    unsigned index;
    bool active;
} AlarmEvent;

typedef struct {
    const Config *config;
    pthread_t worker;
    pthread_mutex_t lock;
    pthread_cond_t ready;
    bool stopping;
    bool enabled;
    AlarmEvent events[QUEUE_SIZE];
    unsigned first;
    unsigned count;
    atomic_uint dropped;
    atomic_uint failed;
} Notifications;

int notifications_start(Notifications *client, const Config *config);
void notifications_queue(void *context, uint32_t changed, uint32_t active);
void notifications_stop(Notifications *client);

#endif
