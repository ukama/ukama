/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

#ifndef BATTERY_CONFIG_H
#define BATTERY_CONFIG_H

#include <net/if.h>
#include <netinet/in.h>
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    struct sockaddr_in address;
    char interface[IF_NAMESIZE];
    char bootId[37];
    char instanceId[37];
    const char *nodeId;
    uint32_t maxAgeMs;
    int listenPort;
    int notifyPort;
} Config;

int config_load(Config *config);

#endif
