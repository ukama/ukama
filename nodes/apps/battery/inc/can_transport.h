/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#ifndef BATTERY_CAN_TRANSPORT_H
#define BATTERY_CAN_TRANSPORT_H

#include <net/if.h>
#include <pthread.h>
#include <stdbool.h>

#include "metrics_store.h"

typedef struct {
    pthread_t thread;
    MetricsStore *store;
    char name[IFNAMSIZ];
    int stopFd;
    bool running;
} CanTransport;

int can_transport_start(CanTransport *transport, const char *interface,
                        MetricsStore *store);
void can_transport_stop(CanTransport *transport);

#endif /* BATTERY_CAN_TRANSPORT_H */
